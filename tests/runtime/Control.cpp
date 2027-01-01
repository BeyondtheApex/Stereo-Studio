#include "runtime/control/Playback.hpp"
#include "runtime/SimulationInput.hpp"
#include "runtime/control/Port.hpp"
#include "contracts/generated/OutputsJson.hpp"
#include <nlohmann/json.hpp>
#include <iostream>
#include <stdexcept>

using namespace studio;
namespace {
using namespace control;
void check(bool ok,const char* message){
    if(!ok)throw std::runtime_error(message);
}
void invalid(std::string_view text){
    try{decode(text);}
    catch(const std::exception&){return;}
    throw std::runtime_error("Malformed IPC accepted: "+std::string(text));
}
void protocol(){
    const auto sample=decode(R"({"version":1,"id":1,"op":"status"})");
    check(sample.op==Op::Status&&sample.id==1,"Missing status");
    for(auto data:{
        R"({"version":2,"id":1,"op":"status"})",
        R"({"version":1,"id":1,"op":"status","view":"left"})",
        R"({"version":1,"id":1,"op":"status","extra":1})",
        R"({"version":1,"id":1,"op":"style"})",
        R"({"version":1,"id":1,"op":"view","view":"other"})",
        R"({"version":1,"id":1,"op":"play","op":"pause"})",
        R"({"version":1,"id":1,"op":"play","\u006fp":"pause"})",
        R"({"version":1,"id":0,"op":"play"})",
        R"({"version":1,"id":2.5,"op":"play"})",
        R"({"version":1,"id":1,"op":"claim","ttlMs":10})",
        R"({"version":1,"id":1,"op":"subscribe","intervalMs":4})",
        R"({"version":1,"id":1,"op":"camera","camera":{}})",
        R"({"version":1,"id":1,"op":"pause","sampleUs":2})",
        R"({"version":1,"id":1,"op":"play","epoch":9007199254740992})",
        R"({"version":1,"id":1,"op":"source"})",
        R"({"version":1,"id":1,"op":"source","source":0})",
        R"({"version":1,"id":1,"op":"play","source":2})",
        R"({"version":1,"id":1,"op":"pose","sampleUs":7,"epoch":1,"ttlMs":100,"pose":{"position":[1,2,3],"pressed":false}})",
        R"({"version":1,"id":1,"op":"pose","source":1,"sampleUs":7,"epoch":1,"ttlMs":100,"pose":{"position":[1,2],"pressed":false}})",
        R"({"version":1,"id":1,"op":"pose","source":1,"sampleUs":7,"epoch":1,"ttlMs":100,"pose":{"position":[1,2,3],"pressed":false,"rotation":[0,0,0,0]}})",
        R"({"version":1,"id":1,"op":"pose","source":1,"sampleUs":7,"epoch":1,"ttlMs":100,"pose":{"position":[1,2,3],"pressed":false,"pressed":true}})",
        R"({"version":1,"id":1,"op":"pause","epoch":-1})",
        R"({"version":1,"id":1,"op":"pause","epoch":{ "x":{} }})",
        R"({"version":1,"id":1,"op":"play","epoch":[]})",
        R"({"version":1,"id":1,"op":"play"}trailing)", "", "[]", "42", "{"
    })invalid(data);
    invalid(std::string(1025,' '));
    invalid(std::string(R"({"version":1,"id":1,"op":"status"})")+'\0'+"other");
    Reply reply{.id=17,.result=Result::Snapshot,.clockUs=9007199254740991LL,.epoch=71};
    reply.status.emplace().gpu=wire::RuntimeGpu{18,.56,2048,0,4};
    check(nlohmann::json::parse(encode(reply)).get<Reply>()==reply,"Wire roundtrip lost precision");
}
void devicesAndSteps(){
    bool paused=false;
    int view{};
    Playback state(paused,view,0,true);
    Input route(true,true);
    Time now=4'000'000;
    uint64_t epoch=3,connection=91;
    auto send=[&](Command c,bool locked=false){
        Reply reply{};
        reply.result=route.accept({c,now,connection},connection,epoch,now,locked,state,&reply);
        return reply;
    };
    auto input=[&](double time){
        Inputs value;
        value.desktop.timestamp=time;
        value.controller.hand=value.controller.grip=true;
        value.controller.source=Owner::Controller;
        value.controller.timestamp=time;
        value.controller.position.y=1.f;
        route.sample(value,connection,epoch,now);
        return value;
    };
    auto raw=input(0);
    uint32_t right=0,left=0;
    for(uint32_t i=1;i<=route.count();++i){
        auto response=send({.op=Op::Source,.source=i});
        check(response.result==Result::Snapshot&&response.source&&response.source->source==i,"Discovery id");
        auto& src=*response.source;
        if(src.provider!=wire::RuntimeProvider::Process){
            check(!src.writable&&src.latest&&src.latest->sampleUs==now,"No native sample");
            check(send({.op=Op::Claim,.epoch=3,.ttlMs=100,.source=i}).result==Result::Disabled,"Claimed native input");
            continue;
        }
        check(src.writable&&!src.claimed&&!src.latest&&
              !send({.op=Op::Source,.source=i},true).source->writable,"Source capabilities");
        if(src.channel==wire::RuntimeChannel::Right)right=i;
        if(src.channel==wire::RuntimeChannel::Left)left=i;
    }
    check(raw.controller.origin.source&&raw.controller.origin!=raw.left.origin&&raw.camera.source&&
          right&&left&&left!=right,"Missing independent devices");
    check(send({.op=Op::Source,.source=route.count()+1}).result==Result::Invalid,"Unknown handle");
    Reply query;
    Command discover{.op=Op::Source,.source=right};
    check(route.accept({discover,now,connection},connection,epoch,now,false,state,&query,true)==Result::Snapshot&&
          query.source&&!query.source->writable,"Recording exposed live motion control");
    Command takeover{.op=Op::Claim,.epoch=3,.ttlMs=100,.source=right};
    check(route.accept({takeover,now,connection},connection,epoch,now,false,state,nullptr,true)==Result::Disabled,
          "Live overrides escaped into recording playback");
    auto pose=decode(R"({"version":1,"id":4,"op":"pose","epoch":3,"source":2,"ttlMs":30,"sampleUs":4000000,
        "pose":{"position":[0.2,1.2,0],"pressed":true,"rotation":[0,0,0,1]}})");
    pose.source=right;
    check(send(pose).result==Result::Unowned,"Unclaimed input");
    for(auto id:{left,right})check(send({.op=Op::Claim,.epoch=3,.ttlMs=100,.source=id}).result==Result::Applied,
                                   "Independent pose leases");
    auto ack=send(pose);
    check(ack.result==Result::Applied&&ack.accepted&&ack.accepted->source==right&&
          send(pose).result==Result::Stale,"Accepted pose or monotonic order");
    pose.source=left;pose.pose->position[0]=-.2f;
    auto other=send(pose);
    auto first=input(.008);
    check(first.left.position.x<0&&first.controller.position.x>0&&first.controller.orientation&&
          first.left.origin==other.accepted&&first.controller.origin==ack.accepted&&!route.owned(),
          "Pose delivery or camera isolation");
    devices::IntentPlan plan;
    InputHistory history;
    auto solve=[&](const Inputs& in,double tick){
        auto w=history.begin(in,epoch,true);
        auto chosen=history.fixed(w,plan,{},tick,nullptr);
        history.finish(w,true,nullptr);
        return chosen;
    };
    auto pressed=solve(first,.009);
    check(pressed.grip&&pressed.origin==ack.accepted,"Wrong solver input");
    pose.source=right;
    for(int i=0;i<2;++i){
        pose.sampleUs=++now;
        pose.pose->pressed=i!=0;
        ack=send(pose);
    }
    auto burst=input(.016);
    check(burst.controller.grip&&burst.controllerRelease&&!solve(burst,.017).grip,"Coalesced away release");
    auto held=input(.021);
    check(solve(held,.025).grip&&held.controller.timestamp==.016,"Repeated edge or stamp");
    // No presentation polls while the worker advances. The lease must
    // expire on the worker timeline and must not alias the next claimant.
    const auto cancel=solve(held,.06);
    check(!cancel.grip&&cancel.cancelled&&cancel.origin==ack.accepted&&
          !solve(held,.07).cancelled,"Expired controller still affected a later tick");
    now+=40'000;
    auto native=input(.08);
    check(!native.lease&&native.controller.grip&&native.controller.origin.source==raw.controller.origin.source,
          "No fallback on expiry");
    check(send({.op=Op::Claim,.epoch=3,.ttlMs=100,.source=right}).result==Result::Applied,"Reclaim");
    pose.sampleUs=++now;
    auto last=send(pose);
    check(last.accepted&&last.accepted->sequence>ack.accepted->sequence&&solve(input(.09),.091).grip,
          "Reclaim reused serial");
    ++connection;
    auto fallback=input(.1);
    auto edge=solve(fallback,.11);
    check(edge.cancelled&&!edge.grip&&edge.origin==last.accepted&&solve(fallback,.12).grip,
          "Disconnect transferred grip to a different source");
    ++epoch;
    check(!solve(input(0),.001).cancelled&&!send({.op=Op::Source,.source=right}).source->latest,
          "Retained control edge across epochs");
    // Exercise takeover without an intervening display. A release, another
    // writer and an epoch cut can all arrive before the next fixed step.
    auto claim=[&](uint32_t id){
        check(send({.op=Op::Claim,.epoch=epoch,.ttlMs=100,.source=id}).result==Result::Applied,
              "Input lease not available after takeover");
    };
    auto update=[&](uint32_t id,bool pressed){
        pose.epoch=epoch;
        pose.source=id;
        pose.sampleUs=++now;
        pose.pose->pressed=pressed;
        pose.pose->position[0]=id==left?-.25f:.25f;
        auto result=send(pose);
        check(result.result==Result::Applied&&result.accepted&&result.accepted->source==id,
              "Lost receipt during controller takeover");
        return *result.accepted;
    };
    claim(left);
    claim(right);
    const auto leftStamp=update(left,false);
    const auto old=update(right,true);
    const auto both=input(.004);
    check(solve(both,.005).origin==old&&both.left.origin==leftStamp,"Independent controls did not engage");
    check(send({.op=Op::Release,.epoch=epoch,.source=right}).result==Result::Applied,
          "Could not release one hand independently");
    claim(right);
    const auto newer=update(right,true);
    const auto swapped=input(.010);
    const auto cancelled=solve(swapped,.011);
    const auto resumed=solve(swapped,.012);
    check(cancelled.cancelled&&!cancelled.grip&&cancelled.origin==old&&
          resumed.grip&&!resumed.cancelled&&resumed.origin==newer&&swapped.left.origin==leftStamp&&
          both.lease!=swapped.lease,"New right-hand owner inherited grip or disturbed the left hand");

    const auto oldConnection=connection++;
    check(route.accept({pose,now,oldConnection},connection,epoch,now,false,state)==Result::Stale,
          "Accepted disconnected controller");
    claim(right);
    const auto reconnected=update(right,true);
    const auto observed=input(.013);
    const auto interrupted=solve(observed,.014);
    check(observed.left.origin!=leftStamp&&interrupted.cancelled&&!interrupted.grip&&interrupted.origin==newer&&
          solve(observed,.015).origin==reconnected,"Reconnect skipped cancellation or retained a detached hand");

    update(right,false);
    update(right,true);
    const auto queued=input(.016);
    check(queued.controllerRelease,"Missing release before generation cut");
    auto pending=history.begin(queued,epoch,true);
    history.finish(pending,true,nullptr);
    ++epoch;
    check(send(pose).result==Result::Stale&&
          !send({.op=Op::Source,.source=right}).source->latest,"Stale sample reactivated a new world");
    claim(right);
    const auto next=update(right,true);
    const auto initial=solve(input(.0),.001);
    check(initial.grip&&!initial.cancelled&&initial.origin==next&&next.sequence>reconnected.sequence,
          "A pending release or stale grip crossed the generation cut");
}
void input(){
    bool paused=false;int view=0;
    Playback player(paused,view,0,true);
    Input in;
    std::uint64_t epoch=3,connection=4;
    Time t=9000000;
    auto apply=[&](const Command& command,bool exact=false){
        return in.accept({command,t,4},connection,epoch,t,exact,player);
    };
    check(apply({.op=Op::Pause,.epoch=2})==Result::Stale&&!paused,"Previous generation paused");
    check(apply({.op=Op::Pause},true)==Result::Disabled&&!paused,"Prefetched state modified");
    check(apply({.op=Op::Pause})==Result::Applied&&paused,"Pause was lost");
    player.key(Op::Play);
    check(!paused,"Native and process state diverged");
    check(apply({.op=Op::View,.view=wire::RuntimeView::Pair})==Result::Applied&&view==2,"View missing");
    check(apply({.op=Op::Capture})==Result::Queued&&player.shot,"No capture edge");
    check(apply({.op=Op::Capture})==Result::Busy&&apply({.op=Op::Restart})==Result::Busy,"Overwrite");
    player.shot=false;player.captureEnabled=false;
    check(apply({.op=Op::Record})==Result::Disabled&&!player.recording,"Recording enabled");
    Command claim{.op=Op::Claim,.epoch=3,.ttlMs=100},camera{.op=Op::Camera,.epoch=3,
        .sampleUs=t,.ttlMs=20,.camera=wire::RuntimeCamera{.1f,.2f,.6f,.9f}};
    check(apply(camera)==Result::Unowned,"Unowned sample");
    check(apply(claim)==Result::Applied&&apply(claim)==Result::Busy,"Ownership");
    check(apply(camera)==Result::Applied&&apply(camera)==Result::Stale,"Reordered input");
    for(int i=1;i<=1000;++i){
        camera.sampleUs=++t;camera.camera->yawRadians=float(i);
        check(apply(camera)==Result::Applied,"Burst lost");
    }
    Controls native;native.yaw=2;
    auto visible=[&]{
        Inputs sample;sample.desktop=native;
        in.sample(sample,connection,epoch,t);return sample.desktop.yaw;
    };
    check(visible()==1000&&native.yaw==2,"Non-absolute camera");
    t+=20000;
    check(visible()==2&&!in.owned()&&apply(camera)==Result::Expired,"Expired lease");
    check(apply(claim)==Result::Applied,"Reacquire");
    camera.sampleUs=t;
    check(apply(camera)==Result::Applied,"Reacquire sample");
    ++connection;
    check(visible()==2&&!in.owned()&&apply({.op=Op::Pause})==Result::Stale,"Prior connection");
    --connection;
    check(apply(claim)==Result::Applied&&apply(camera)==Result::Applied,"Reconnect sample");
    ++epoch;
    check(visible()==2&&!in.owned()&&apply(camera)==Result::Stale,"Late prior-world input");
}
}
int main()try{
    protocol();input();devicesAndSteps();
    std::cout<<"IPC contracts, native controls, 1000 camera updates, expiry and generations passed\n";
    return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
