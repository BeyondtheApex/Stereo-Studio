#include "bridge/Events.hpp"
#include "bridge/Records.hpp"
#include "runtime/Mailbox.hpp"
#include "gpu/Device.hpp"
#include <array>
#include <chrono>
#include <thread>
#include <cstdio>
#include <cstring>

namespace {
using namespace studio;
namespace c=control;
using Root=const std::filesystem::path&;
template<class F>void reject(F&& f){
    try{f();}catch(const std::exception&){return;}
    throw std::runtime_error("Expected invalid event binding");
}
void serve(Device& d,Root root,Root module,std::string_view channel){
    std::array modules{runtime::Module{"events",module}};
    runtime::Host world;
    world.load(root/"EventWorld.ir.json",modules);
    auto seed=render::Plan::load(root/"Produce.ir.json");
    render::Executor initial(d,seed,1);
    auto input=initial.publish(*initial.execute(0),seed.output("screen"),0);
    render::Session session(d,root/"Events.ir.json");
    bridge::Events events(world,session);
    auto scene=session.unit("scene"),preview=session.unit("preview"),capture=session.unit("capture");
    bridge::Records ecs(d,session.plan(scene),"transforms",world,"transforms","translation-id",16,2);
    std::array values{render::HostValue{session.source("neutral"),input},
                      render::HostValue{session.source("scene/transforms"),ecs.sample(world).value().records}};
    auto replacement=render::Session::prepare(root/"reorder.json");
    runtime::Mailbox mailbox(world,channel);
    using Steady=std::chrono::steady_clock;
    auto start=Steady::now();
    uint64_t clients=0,tick=0;
    for(uint32_t frame=1;frame<=1350;++frame){
        while(tick<frame*4/3){
            auto step=mailbox.step();
            events.observe(step);
            ++tick;
            clients=std::max(clients,mailbox.connection());
        }
        auto v=world.version();
        events.advance({{v.world,v.generation,frame,double(frame)/90.},values});
        STUDIO_VK(d.wait(d.submittedPoint(),5'000'000'000ull));
        session.poll();
        ensure(bool(session.decision(scene).receipt),"IPC blocked scene");
        if(auto shot=session.decision(preview).receipt){
            auto image=session.read(preview,*shot,0).value();
            ensure(image.size()==140&&image[0]==std::byte{255}&&image[1]==std::byte{},"IPC produced wrong photo");
        }
        if(session.costs(preview).accepted==1&&session.costs(capture).accepted==1){
            auto old=scene;
            events.replace(replacement);
            reject([&]{session.decision(old);});
            scene=session.unit("scene");preview=session.unit("preview");capture=session.unit("capture");
            values[0].source=session.source("neutral");
            values[1].source=session.source("scene/transforms");
        }
        if(clients>=2&&!mailbox.connection()&&session.costs(capture).accepted>=4){
            ensure(session.costs(scene).accepted==frame,"Slow reader interrupted the display");
            ensure(session.costs(preview).accepted==2&&session.costs(capture).accepted==4,
                   "IPC duplicate replay or lost exposure");
            std::printf("event-ipc connections=%llu ticks=%llu frames=%u images=2 slices=4 live-reorder=1\n",clients,tick,frame);
            return;
        }
        std::this_thread::sleep_until(start+std::chrono::microseconds(uint64_t(frame)*1000000/90));
    }
    throw std::runtime_error("No completion from the IPC test client");
}
void run(Device& d,Root root,Root module){
    std::array modules{runtime::Module{"events",module}};
    runtime::Host world;
    world.load(root/"EventWorld.ir.json",modules);
    runtime::Mailbox mailbox(world);
    uint32_t port=0;
    for(auto& p:mailbox.ports())if(std::strcmp(reinterpret_cast<const char*>(p.name.data()),"local.fire")==0)
        port=p.port;
    ensure(port,"Missing fire port");
    auto seed=render::Plan::load(root/"Produce.ir.json");
    render::Executor initial(d,seed,1);
    auto input=initial.publish(*initial.execute(0),seed.output("screen"),0);
    render::Session session(d,root/"Events.ir.json");
    bridge::Events events(world,session);
    auto prepare=render::Session::prepare(root/"reorder.json");
    auto broken=render::Session::prepare(root/"unknown.json");
    bridge::Records ecs(d,session.plan(session.unit("scene")),"transforms",world,"transforms","translation-id",16,2);
    uint64_t connection=1,tick=0,serial=0;
    auto request=[&](c::Command cmd,c::Time us){
        cmd.id=uint32_t(++serial);
        cmd.epoch=1;
        return mailbox.request({cmd,us,connection},connection,us);
    };
    auto send=[&](c::Time sample){
        c::Command command;
        command.op=c::Op::Send;command.port=port;command.ttlMs=1;
        command.value.emplace().words[0]=uint32_t(tick);
        return request(command,sample);
    };
    auto status=[&](int64_t ticket,c::Time now){
        c::Command cmd;
        cmd.op=c::Op::Receipt;cmd.ticket=ticket;
        return request(cmd,now);
    };
    auto key=world.entity("pieces","near");
    for(uint32_t frame=1;frame<=90;++frame){
        while(tick<frame*4/3){
            ++tick;
            c::Time now=c::Time(tick*10000);
            uint32_t n=tick==1?8:tick==3||tick==4||tick==48||tick==60||tick==61||tick==100;
            int64_t ticket{};
            for(uint32_t i=0;i<n;++i){
                auto reply=send(now);
                ensure(reply.result==c::Result::Queued,"Command was not queued");
                ticket=reply.receipt->ticket;
            }
            if(tick==1)ensure(send(now).result==c::Result::Busy,"Unbounded event queue");
            if(tick==48)++connection;
            if(tick==60)now+=1000;
            auto step=mailbox.step(connection,now);
            if(ticket){
                auto response=status(ticket,now);
                if(tick==48)ensure(response.result==c::Result::Stale,"Stale command applied");
                else if(tick==60)ensure(response.result==c::Result::Expired,"Expired command applied");
                else ensure(response.result==c::Result::Applied&&response.receipt->tick==int64_t(tick),
                    "No effective command step");
            }
            ensure(events.observe(step)&&!events.observe(step),"Step replayed or skipped");
            if(tick==61){
                reject([&]{events.replace(broken);});
                events.replace(prepare);
            }
        }
        if(frame==31){
            std::array<float,4> row{5,2,.25,1};
            world.put(ecs.column(),key,std::as_bytes(std::span(row)));
        }
        auto v=world.version();
        auto stamp=render::Sample{v.world,v.generation,frame,double(frame)/90.};
        std::array values{render::HostValue{session.source("neutral"),input},
                          render::HostValue{session.source("scene/transforms"),ecs.sample(world).value().records}};
        events.advance({stamp,values});
        STUDIO_VK(d.wait(d.submittedPoint(),10'000'000'000ull));
        session.poll();
        const auto scene=session.unit("scene");
        ensure(session.decision(scene).receipt.has_value()&&world.version()==v,"Missing display or advanced a world");
        auto ids=session.read(scene,*session.decision(scene).receipt,session.plan(scene).output("ids")).value();
        uint32_t sample{};
        std::memcpy(&sample,ids.data()+(3*32+3)*4,4);
        ensure(sample==uint32_t(frame<31),"Updated row or visibility did not reach the display");
        for(auto name:{"meter","preview","capture"}){
            const auto unit=session.unit(name);
            auto& decision=session.decision(unit);
            if(!decision.receipt)continue;
            auto image=session.read(unit,*decision.receipt,0).value();
            for(size_t i=0;i<image.size();++i)
                ensure(image[i]==(i%4==0||i%4==3?std::byte{255}:std::byte{}),"Event read wrong pixels");
            if(decision.iteration)ensure(decision.sample.sequence==frame-1,"Unfrozen progressive input");
        }
    }
    auto count=[&](std::string_view name){return session.costs(session.unit(name)).accepted;};
    std::printf("event-bridge fixed=%llu display=%llu camera=%llu meter=%llu preview=%llu capture=%llu "
        "signals=%llu coalesced=%llu uploaded=%llu\n",tick,count("scene"),count("camera"),count("meter"),
        count("preview"),count("capture"),events.signals(),events.coalesced(),ecs.costs().uploadedBytes);
    ensure(tick==120&&count("scene")==90&&count("camera")==15&&count("meter")==30&&
        count("preview")==4&&count("capture")==8&&events.signals()==38&&events.coalesced()==46&&
        ecs.costs().uploadedBytes==64,"Clock, event delivery or table cost changed");
    world.load(root/"EventWorld.ir.json",modules);
    reject([&]{events.observe(world.step());});
    reject([&]{mailbox.step();});
    world.close();
}
}
int main(int argc,char** argv)try{
    studio::ensure(argc==3||argc==4,"Expected program directory and event module");
    studio::Device device;
    device.init({},true,UINT32_MAX,14);
    if(argc==4)serve(device,argv[1],argv[2],argv[3]);
    else run(device,argv[1],argv[2]);
    device.destroy();
    studio::ensure(!device.validationErrors&&!device.validationWarnings,"Event bridge validation diagnostics");
    return 0;
}catch(const std::exception& e){
    std::fprintf(stderr,"Event bridge failed: %s\n",e.what());
    return 1;
}
