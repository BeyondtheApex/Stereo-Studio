#include "renderer/Session.hpp"
#include "gpu/Device.hpp"
#include "../QueueGate.hpp"
#include <array>
#include <cstdio>

namespace {
using namespace studio;
using namespace studio::render;
using Root=const std::filesystem::path&;
template<class F>void reject(F f,std::string_view message={}){
    try{f();}catch(const std::exception& e){
        if(!message.empty()&&!std::string_view(e.what()).contains(message))throw;
        return;
    }
    throw std::runtime_error("Expected session admission failure");
}
void wait(Device& device,Session& s){
    STUDIO_VK(device.wait(device.submittedPoint(),10'000'000'000ull));
    s.poll();
}
void pixels(std::span<const std::byte> bytes,bool red){
    ensure(bytes.size()==7*5*4,"Wrong session image dimensions");
    for(size_t i=0;i<bytes.size();++i){
        const bool set=i%4==3||((i%4==0)==red);
        ensure(bytes[i]==(set?std::byte{255}:std::byte{}),"Unexpected session pixel");
    }
}
void image(Session& s,Unit u,bool red){
    const auto& result=s.decision(u);
    ensure(result.state==Delivery::Submitted&&result.receipt&&s.ready(u,*result.receipt),"Missing image");
    pixels(s.read(u,*result.receipt,s.plan(u).output("cpu")).value(),red);
}
void clocks(Device& d,Root root,const Input& initial){
    Session s(d,root/"Session.ir.json");
    auto display=s.unit("display"),camera=s.unit("camera"),overlay=s.unit("overlay");
    auto photo=s.unit("photo"),quick=s.unit("quick"),echo=s.unit("echo"),exact=s.unit("exact");
    std::array values{HostValue{s.source("empty"),initial}};
    auto trigger=s.event("shutter"),replay=s.event("replay");
    reject([&]{s.unit("ghost");});
    reject([&]{s.event("ghost");});
    reject([&]{s.source("camera/image");});
    auto at=[](uint64_t frame){return Sample{77,1,frame+1,double(frame)/90.,int64_t(frame+1)*11111111};};
    auto invalid=values;
    invalid[0].input.sample.extent.width++;
    reject([&]{s.advance({at(0),invalid});});
    std::array duplicate{values[0],values[0]};
    reject([&]{s.advance({at(0),duplicate});});
    std::array events{Signal{trigger,1},Signal{trigger,2}};
    reject([&]{s.advance({at(0),values,events});});
    ensure(!s.costs(camera).accepted,"Invalid pulse submitted work");
    uint64_t frozenVersion=0;
    for(uint32_t i=0;i<90;++i){
        std::array<Signal,2> signals{};
        uint32_t n=0;
        if(i==3||i==4||i==5)signals[n++]={trigger,i==5?2ull:1ull};
        if(i==20||i==21)signals[n++]={replay,i,i==20?19ull:2ull};
        if(i==41)signals[n++]={trigger,3};
        Pulse pulse{at(i),values,std::span(signals).first(n),true,(i==3||i==4||i==41)?399u:400u};
        s.advance(pulse);
        wait(d,s);
        auto& c=s.decision(camera);
        ensure(bool(c.receipt)==(i%6==0)&&!c.skipped,"Wrong 15 Hz cadence");
        auto& a=s.decision(display);
        ensure(a.inputs.size()==1&&a.inputs[0].initial==!i,"Wrong initial image");
        if(i)ensure(a.inputs[0].sequence==uint64_t((i-1)/6)*6+1,"Wrong most recent completion");
        auto& b=s.decision(overlay);
        ensure(b.inputs.size()==1&&b.inputs[0].sequence==i+1&&
            b.inputs[0].version==a.receipt->point.value,"Current edge did not use this exact submission");
        image(s,display,false);
        image(s,overlay,true);
        image(s,echo,i%2!=0);
        auto& p=s.decision(photo);
        if(i>=3&&i<=7){
            if(i==3)frozenVersion=a.receipt->point.value;
            ensure(p.request==1&&p.sample==at(3)&&p.inputs[0].version==frozenVersion,"Exposure did not stay frozen");
            if(i<5)ensure(p.state==Delivery::Deferred&&!p.receipt,"Over-budget work submitted");
            else{
                ensure(p.iteration==i-5&&p.last==(i==7),"Wrong progressive cursor");
                image(s,photo,true);
            }
            if(i==4||i==5)ensure(p.rejected==i-3,"Duplicate or occupied event not reported");
        }else if(i==41){
            ensure(p.state==Delivery::Deferred&&s.cancel(photo,3)&&!s.cancel(photo,3),"Cancellation failed");
        }else ensure(p.state==Delivery::Idle,"Unexpected progressive work");
        if(i==3||i==5||i==41)image(s,quick,true);
        if(i==4)ensure(s.decision(quick).state==Delivery::Duplicate,"Replayed a trigger");
        if(i==20){
            image(s,exact,false);
            ensure(s.decision(exact).inputs[0].sequence==19,"Wrong exact input");
        }
        if(i==21)ensure(s.decision(exact).state==Delivery::Missing,"Missing exact sample was replaced");
    }
    auto accepted=[&](Unit u){return s.costs(u).accepted;};
    ensure(accepted(display)==90&&accepted(camera)==15&&accepted(overlay)==90&&accepted(photo)==3&&
        accepted(quick)==3&&accepted(exact)==1&&accepted(echo)==90,"Wrong work totals");
    ensure(s.costs(photo).cancelled==1&&s.costs(photo).rejected==2&&s.costs(photo).deferred==3&&
           s.costs(camera).executor.resources.readbackBytes==0&&s.costs(camera).executor.resources.uploadBytes==0&&
           s.costs(overlay).executor.resources.uploadBytes==0,"Unexpected cancellation, upload or readback");
    reject([&]{s.advance({at(89),values});},"Stale");
    s.pause(camera,true);
    for(uint32_t i=90;i<=96;++i){
        s.advance({at(i),values});wait(d,s);
        ensure(s.decision(camera).state==Delivery::Paused,"Paused camera ran");
        image(s,overlay,true);
    }
    ensure(s.costs(display).expired==5&&s.decision(display).inputs[0].initial,"Expired view was sampled");
    s.advance({at(97)});wait(d,s);
    ensure(s.decision(display).state==Delivery::Expired&&s.decision(overlay).state==Delivery::Missing,
        "Expired input without placeholder was accepted");
    s.pause(camera,false);
    s.advance({at(98),values});wait(d,s);
    ensure(s.decision(camera).skipped==1,"Missed camera deadlines were hidden");
    auto last=s.decision(echo).receipt.value();
    auto lease=s.publish(echo,last,s.plan(echo).output("color"),0);
    auto oldVersion=lease.producer.version;
    reject([&]{s.replace(root/"cycle.json");},"overlay -> display -> overlay");
    ensure(s.ready(echo,last),"A bad replacement lost the old execution");
    auto oldInputs=values;
    s.replace(root/"reverse.json");
    reject([&]{s.plan(camera);},"Stale");
    reject([&]{s.advance({at(99),oldInputs});},"Stale");
    values[0].source=s.source("empty");
    display=s.unit("display");camera=s.unit("camera");echo=s.unit("echo");
    s.advance({at(99),values});wait(d,s);
    ensure(s.decision(echo).inputs[0].version==oldVersion&&accepted(camera)==16,
        "Reordering lost history or restarted the camera");
    lease={};
    s.invalidate(camera);
    s.advance({at(100),values});wait(d,s);
    ensure(s.decision(display).inputs[0].initial&&!s.decision(echo).inputs[0].initial,
        "Selective invalidation touched an unrelated view");
    auto jump=at(0);jump.epoch=2;
    s.advance({jump,values});wait(d,s);
    ensure(s.decision(display).inputs[0].initial&&s.decision(echo).inputs[0].initial,"History crossed epochs");
    reject([&]{s.advance({at(101),values});},"Stale");
    std::printf("session display=90 fixed=15 echo=90 overlay=90 event=3 exact=1 progressive=3 "
        "duplicates=1 occupied=1 deferred=3 cancel=1 expired=6 reorder=1 reset=1\n");
}
void staged(Device& d,Root root,const Input& initial){
    Session s(d,root/"Session.ir.json");
    auto fresh=Session::prepare(root/"changed.json");
    auto same=Session::prepare(root/"reverse.json");
    auto echo=s.unit("echo");
    auto owner=s.installation();
    std::array old{HostValue{s.source("empty"),initial}};
    auto sample=[](uint32_t i){return Sample{11,1,i,(i-1)/90.};};
    s.advance({sample(1),old});
    auto submitted=d.submittedPoint();
    auto last=s.decision(echo).receipt.value();
    auto retained=s.publish(echo,last,s.plan(echo).output("color"),0);
    std::array values=old;
    std::array<Signal,2> triggers{};
    Pulse trial{sample(2),values};
    auto connect=[&](const Connections& keys){
        ensure(keys.installation()!=owner&&keys.unit("echo").owner==keys.installation(),"Staging reused live keys");
        values[0].source=keys.source("empty");
        triggers[0]=triggers[1]=Signal{keys.event("shutter"),1};
    };
    ensure(!s.stage(fresh,[&](const Connections& keys){
        connect(keys);
        ensure(!keys.retained(keys.unit("echo")),"Changed executor retained");
        return std::nullopt;
    }),"Cancelled installation succeeded");
    auto cancelled=values;
    reject([&]{s.stage(fresh,[&](const Connections&){return Pulse{sample(2),cancelled};});},"Stale");
    reject([&]{s.stage(fresh,[&](const Connections& keys){keys.source("typo");return trial;});},"Unknown");
    reject([&]{s.stage(fresh,[&](const Connections&){return Pulse{sample(2)};});},"Missing");
    reject([&]{s.stage(fresh,[&](const Connections& keys){
        connect(keys);return Pulse{sample(2),values,triggers};
    });},"trigger");
    reject([&]{s.stage(fresh,[&](const Connections& keys){
        connect(keys);values[0].input.sample.extent.height++;return trial;
    });});
    values[0].input=initial;
    reject([&]{s.stage(same,[&](const Connections& keys){
        connect(keys);return Pulse{sample(1),values};
    });},"Stale");
    reject([&]{s.stage(same,[&](const Connections&){s.advance({sample(2),old});return trial;});},"staging");
    reject([&]{s.stage(same,[&](const Connections&){s.replace(fresh);return trial;});},"staging");
    ensure(s.installation()==owner&&s.costs(echo).accepted==1&&retained.lease&&
           d.submittedPoint().value==submitted.value,"Staging changed the old execution");
    wait(d,s);
    image(s,echo,false);
    s.advance({sample(2),old});wait(d,s);
    image(s,echo,true);
    ensure(s.decision(echo).inputs[0].version==retained.producer.version,"Lost reader after rejection");
    trial.sample=sample(3);
    ensure(s.stage(same,[&](const Connections& keys){
        connect(keys);
        ensure(keys.retained(keys.unit("echo"))==echo,"Reordering lost the old receipt key");
        return trial;
    }),"Review did not install");
    reject([&]{s.advance({sample(3),old});},"Stale");
    reject([&]{s.advance({sample(3),cancelled});},"Stale");
    s.advance(trial);wait(d,s);
    echo=s.unit("echo");
    image(s,echo,false);
    ensure(s.costs(echo).accepted==3&&s.decision(echo).inputs[0].sequence==2&&retained.lease,
           "Staging repeated a pulse or lost history");
    std::printf("session stage=1 rollback=8 cancelled=1 old_reader=1 stale_after_swap=2\n");
}
void backpressure(Device& d,Root root,const Input& initial){
    Session s(d,root/"Session.ir.json");
    std::array values{HostValue{s.source("empty"),initial}};
    auto echo=s.unit("echo");
    auto advance=[&](uint32_t index){
        s.advance({{1,1,index,double(index)/90.},values});
        wait(d,s);
    };
    std::array<Input,3> pinned{};
    for(uint32_t i=0;i<3;++i){
        advance(i+1);
        pinned[i]=s.publish(echo,*s.decision(echo).receipt,s.plan(echo).output("color"),0);
    }
    advance(4);
    ensure(s.decision(echo).state==Delivery::Busy&&s.costs(echo).busy==1,"Reader lease overwritten");
    image(s,s.unit("display"),false);
    pinned[0]={};
    advance(5);
    image(s,echo,true);
    pinned={};
    s.advance({{1,1,6,.1},values});
    auto view=s.publish(echo,*s.decision(echo).receipt,s.plan(echo).output("color"),0);
    s.replace(root/"changed.json");
    values[0].source=s.source("empty");
    s.advance({{1,1,7,.2},values});
    wait(d,s);
    ensure(s.decision(s.unit("echo")).inputs[0].initial&&view.lease&&
           s.costs(s.unit("echo")).executor.pipelineHits==1,"Lost lease or failed to reuse the cache");
    std::printf("session pins=3 busy=1 resume=1 replacement=1\n");
}
void commandPools(Device& d,Root root,const Input& initial){
    Session s(d,root/"Session.ir.json");
    auto original=Session::prepare(root/"Session.ir.json");
    auto changed=Session::prepare(root/"changed.json");
    auto sample=[](uint32_t i){return Sample{17,1,i,double(i)/90.};};
    auto advance=[&](uint32_t i){
        std::array values{HostValue{s.source("empty"),initial}};
        s.advance({sample(i),values});
    };
    for(unsigned i=1;i<=3;++i){advance(i);wait(d,s);}
    auto echo=s.unit("echo");
    auto previous=s.publish(echo,*s.decision(echo).receipt,s.plan(echo).output("color"),0);
    auto id=s.installation();
    ensure(!s.stage(changed,[](const Connections&){return std::optional<Pulse>{};}),"Cancelled command transfer");
    reject([&]{s.stage(changed,[&](const Connections&){return Pulse{sample(4)};});});
    ensure(s.installation()==id&&s.costs(echo).accepted==3&&
           !s.costs(echo).executor.retainedCommandPools,"Failed installation changed active commands");
    s.replace(changed);
    echo=s.unit("echo");
    ensure(s.costs(echo).executor.retainedCommandPools==3&&previous.lease,"Idle commands or reader lost");
    for(unsigned i=4;i<=7;++i){advance(i);wait(d,s);}
    s.replace(original);
    echo=s.unit("echo");
    ensure(s.costs(echo).executor.retainedCommandPools==3,"Shrink reused the wrong pool count");
    advance(8);wait(d,s);
    image(s,echo,false);
    // Leave a queue submission unresolved while replacing the same track.
    // The next owner must use fresh pools and must not wait for this one.
    gpu::test::QueueGate gate(d);
    gate.hold();
    advance(9);
    auto late=s.publish(echo,*s.decision(echo).receipt,s.plan(echo).output("color"),0);
    gate.afterSubmit();
    s.replace(changed);
    echo=s.unit("echo");
    ensure(!s.costs(echo).executor.retainedCommandPools,"Pending command pool transferred");
    gate.release();
    wait(d,s);
    advance(10);wait(d,s);
    image(s,echo,false);
    ensure(late.lease&&previous.lease,"Installation revoked a published reader");
    // Both earlier tracks have retired. Sample both real images through
    // another executor. Frame 3 and frame 9 have opposite history colors.
    const auto& filter=s.plan(echo);
    Executor reader(d,filter,2);
    auto first=reader.execute(0,std::span(&previous,1)).value();
    auto second=reader.execute(1,std::span(&late,1)).value();
    wait(d,s);
    pixels(reader.read(first,filter.output("cpu")).value(),true);
    pixels(reader.read(second,filter.output("cpu")).value(),false);
    std::printf("command pools grow=3 shrink=3 rejected=1 cancelled=1 blocked_reuse=0 read_after_retire=2\n");
}
void run(Device& d,Root root){
    auto plan=Plan::load(root/"Produce.ir.json");
    Executor seed(d,plan,1);
    auto receipt=seed.execute(0).value();
    auto initial=seed.publish(receipt,plan.output("screen"),0);
    clocks(d,root,initial);
    staged(d,root,initial);
    backpressure(d,root,initial);
    commandPools(d,root,initial);
}
}
int main(int argc,char** argv)try{
    if(argc==3&&std::string_view(argv[1])=="--check"){
        studio::render::Session::check(argv[2]);
        return 0;
    }
    studio::ensure(argc==2,"Expected a session directory");
    studio::Device device;
    device.init({},true,UINT32_MAX,14);
    run(device,argv[1]);
    device.destroy();
    studio::ensure(!device.validationErrors&&!device.validationWarnings,"Session validation diagnostics");
    return 0;
}catch(const std::exception& e){
    std::fprintf(stderr,"Session: %s\n",e.what());return 1;
}
