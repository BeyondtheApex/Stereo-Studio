#include "runtime/StudioSource.hpp"
#include "runtime/Behaviors.hpp"
#include "runtime/entities/Registry.hpp"
#include "runtime/entities/Scene.hpp"
#include "runtime/World.hpp"
#include "contracts/generated/OutputsJson.hpp"
#include <nlohmann/json.hpp>
#include <cmath>
#include <iostream>
#include <string>

namespace {
using namespace studio;
using Json=nlohmann::json;
using Id=contract::PropertyId;
using Result=Behaviors::Result;
namespace ecs=studio::entities;

void require(bool ok,const char* msg){if(!ok)throw std::runtime_error(msg);}
void close(float x,float expected,const char* msg){require(std::abs(x-expected)<1.e-5f,msg);}
Json action(const char* op,Id id,Json value=nullptr,const char* actor=nullptr){
    Json result={{"op",op},{"target",{{"property",uint32_t(id)}}}};
    if(!value.is_null())result["value"]=std::move(value);
    if(actor)result["target"]["actor"]=actor;
    return result;
}
Json document(const fs::path& path){
    Json ir=StudioSource::readDocument(path);
    ir["tracks"]=Json::array({{{"target","camera.yaw"},{"keys",Json::array({
        {{"t",0},{"value",.2},{"ease","linear"}},{{"t",1},{"value",.6},{"ease","linear"}}})}}});
    ir["sequence"]={{"version",1},{"markers",Json::array({{{"at",.125},{"name","warm"}},
        {{"at",.25},{"name","set"}},{{"at",.5},{"name","restore"}}})}};
    auto& plan=ir["behaviors"];
    plan["version"]=1;
    auto rule=[&](Json when,std::vector<Json> actions){
        plan["rules"].push_back({{"when",std::move(when)},{"actions",std::move(actions)}});
    };
    rule({{"event","marker"},{"marker","warm"}},{{{"op","capture"}}});
    rule({{"event","marker"},{"marker","set"}},{
        action("scalar",Id::CameraYaw,1.),action("scalar",Id::LightPower,8.),
        action("flag",Id::ActorTrackEyes,true),action("scalar",Id::ActorRightGrip,.9),
        action("components",Id::ActorFeet,{.5,.2,-.1},"guest"),
        action("components",Id::ActorLeftRotation,{0,0,2,2},"guest"),
        action("scalar",Id::ActorLeftGrip,.4,"guest")});
    rule({{"event","marker"},{"marker","set"},{"owner","timeline"},{"from",.25},{"until",.5}},
        {action("scalar",Id::CameraYaw,2.),{{"op","capture"}}});
    rule({{"event","marker"},{"marker","set"},{"until",.25}},
        {action("scalar",Id::CameraYaw,3.)});
    rule({{"event","marker"},{"marker","restore"}},{
        action("restore",Id::CameraYaw),action("restore",Id::LightPower),
        action("restore",Id::ActorTrackEyes),action("restore",Id::ActorRightGrip),
        action("restore",Id::ActorFeet,nullptr,"guest"),action("restore",Id::ActorLeftRotation,nullptr,"guest"),
        action("restore",Id::ActorLeftGrip,nullptr,"guest")});
    rule({{"event","release"},{"cancelled",true}},{action("scalar",Id::LightPower,12.)});
    rule({{"event","ownership"},{"left",true},{"owner","controller"}},{action("scalar",Id::CameraYaw,4.)});
    return ir;
}

std::unique_ptr<Behaviors> build(const Program& program,const Sequence& sequence,ecs::Scene& scene,const Evaluation& e){
    scene.bindActor("$lead",ecs::Model{});
    scene.bindActor("guest",ecs::Model{});
    return Behaviors::compile(program,sequence,scene,e);
}

void verify(const fs::path& path){
    const auto ir=document(path);
    auto p=StudioSource::compile(path,ir);
    auto seq=Sequence::read(p);
    Evaluation e;
    p.init(e);
    const auto light=e.scene.light.keyPower;
    ecs::Scene scene(e.scene.world);
    auto run=build(p,seq,scene,e);
    require(run&&run->affectsRoles()&&run->requiresHost(),"Lost event or secondary dependencies");
    require(scene.registry().has<CaptureReceiver>(scene.stage()),"Unregistered shutter");
    const auto guest=scene.actor("guest");
    const auto receiver=scene.registry().get<PropertyReceiver>(guest);
    require(receiver&&receiver->lane==1,"Unregistered actor");
    auto role=Program::role({},p.duration());
    Evaluation other;
    auto token=scene.world();
    run->reset(token,1,.2);
    Signals signals;
    signals.behaviors=run.get();
    Inputs in;
    bool cut=false,take=false;
    auto sample=[&](double t){
        p.prepare(float(t),e);
        signals.cross(seq,in,t,1,120,cut,take,.2);
        p.finish(e,run->edits());
        role.sampleRole(float(t),other,run->edits(1));
    };
    sample(.125);
    require(!run->capture()&&run->status.last.status==Result::BeforeStart,"Seek fired earlier shutter");
    sample(.25);
    require(run->capture()&&!run->capture(),"Shutter delivery");
    require(run->status.last.applied==9&&run->status.last.tick==30,"Event order, owner or interval filter");
    close(e.scene.camera.yaw,2,"Last write did not win");
    close(e.scene.light.keyPower,8,"Stage override lost");
    require(e.pose.trackEyes&&e.rightCurl,"Lead property or derived binding missing");
    close(e.pose.rightGrip,.9f,"Lead grip");
    close(other.pose.feet.x,.5f,"Independent role");
    close(other.pose.leftGrip,.4f,"Role grip");
    close(other.pose.leftRotation.w,std::sqrt(.5f),"Unnormalized rotation");
    const auto received=run->status.received;
    sample(.25);
    require(run->status.received==received&&!run->capture(),"Repeated sample re-fired a cue");
    sample(.375);
    close(e.scene.camera.yaw,2,"Track erased persistent command");
    sample(.5);
    close(e.scene.camera.yaw,.4f,"Did not restore moving track");
    close(e.scene.light.keyPower,light,"Did not restore untracked stage value");
    require(!e.rightCurl&&!e.pose.trackEyes,"Did not restore lead binding");
    close(other.pose.feet.x,0,"Did not restore role");
    close(other.pose.leftGrip,.03f,"Did not restore role default");

    // The bounded log is diagnostic only. Exercise every action past its end.
    for(unsigned i=0;i<600;++i)signals.push({EventType::Touch,61,1,.51});
    signals.push({EventType::Release,62,1,.52,0,Owner::Timeline,false,true});
    require(signals.count==signals.items.size()&&signals.missed&&run->status.last.applied==1,
            "Diagnostic saturation lost a release");
    p.prepare(.52f,e);
    p.finish(e,run->edits());
    close(e.scene.light.keyPower,12,"Cancelled release did not run");
    signals.push({EventType::Ownership,63,1,.53,0,Owner::Controller,true});
    p.prepare(.53f,e);
    p.finish(e,run->edits());
    close(e.scene.camera.yaw,4,"Left owner filter ignored");

    Event event{EventType::Marker,30,1,.25,1,Owner::Timeline};
    const auto serial=signals.serial+1;
    event.firstInputTick=31;
    auto receipt=run->receive(token,serial,event);
    require(receipt.applied==9&&receipt.tick==30&&receipt.firstInputTick==31&&run->capture(),"Direct receipt");
    require(run->receive(token,serial,event).status==Result::Replay&&!run->capture(),"Duplicate event");
    require(run->receive(token,serial-1,event).status==Result::Replay,"Out of order event");
    ecs::Scene second(e.scene.world);
    auto otherSystem=build(p,seq,second,e);
    otherSystem->reset(second.world(),1);
    require(otherSystem->receive(token,serial,event).status==Result::StaleWorld,"Foreign world");
    scene.reset();
    require(!scene.alive(guest),"Old receiver survived reset");
    run->reset(scene.world(),2);
    require(run->receive(token,serial,event).status==Result::StaleWorld,"Old world token");
    require(run->receive(scene.world(),serial,event).status==Result::StaleEpoch,"Old epoch");
    event.epoch=2;
    require(run->receive(scene.world(),1,event).applied==9,"Failed to restart sequence");
    auto invalid=event;
    invalid.at=std::numeric_limits<double>::quiet_NaN();
    require(run->receive(scene.world(),2,invalid).status==Result::Invalid,"Accepted invalid time");
    auto rejected=[&](Event e){
        const auto result=run->receive(scene.world(),2,e);
        require(result.status==Result::Invalid&&!result.firstInputTick,"Invalid edge escaped validation");
    };
    invalid=event;invalid.value=uint32_t(seq.markers.size());rejected(invalid);
    invalid=event;invalid.owner=static_cast<Owner>(255);rejected(invalid);
    invalid=event;invalid.cancelled=true;rejected(invalid);
    invalid=event;invalid.leftHand=true;rejected(invalid);
    invalid=event;invalid.firstInputTick=29;rejected(invalid);
    require(run->receive(scene.world(),2,event).status==Result::Applied,"Rejection consumed a serial");

    auto fail=[&](auto mutate,std::string_view expected){
        auto bad=ir;
        mutate(bad["behaviors"]["rules"][1]);
        try{
            auto broken=StudioSource::compile(path,bad);
            ecs::Scene object(e.scene.world);
            auto unused=build(broken,seq,object,e);
        }catch(const std::exception& ex){
            require(std::string_view(ex.what()).contains(expected),ex.what());
            return;
        }
        throw std::runtime_error("Invalid rule accepted");
    };
    fail([](Json& rule){rule["when"]["marker"]="typo";},"invalid marker");
    fail([](Json& rule){rule["when"]["left"]=false;},"hand filter");
    fail([](Json& rule){rule["when"]["from"]=1;rule["when"]["until"]=1;},"invalid interval");
    fail([](Json& rule){rule["actions"][0]["target"]["property"]=4000000000u;},"property ID");
    fail([](Json& rule){rule["actions"][0]["target"]["actor"]="$lead";},"stage property");
    fail([](Json& rule){rule["actions"][4]["target"]["actor"]="missing";},"unknown property receiver");
    fail([](Json& rule){rule["actions"][0]["target"]["property"]=uint32_t(Id::ActorTrackEyes);},"value does not match");
    fail([](Json& rule){rule["actions"][3]["value"]=1.01;},"value does not match");
    fail([](Json& rule){rule["actions"][5]["value"]={0,0,0,0};},"value does not match");
    fail([](Json& rule){rule["actions"][4]["value"]={0,0,0,0};},"value does not match");
}
}
int main(int argc,char** argv){
    try{
        if(argc!=2)return 2;
        verify(argv[1]);
        std::cout<<"Event admission, property restoration, clock edges, replay and bounded feedback passed\n";
        return 0;
    }catch(const std::exception& ex){
        std::cerr<<ex.what()<<'\n';
        return 1;
    }
}
