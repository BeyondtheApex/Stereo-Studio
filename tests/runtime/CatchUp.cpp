// A display outage crosses a complete short press. Use the player world,
// command recording, real GPU state and normal two-layer submissions.
#include "runtime/Session.hpp"
#include <chrono>
#include <iostream>
#include <thread>

namespace {
using namespace studio;

void run(Device& d,const fs::path& root,const fs::path& ir,const fs::path& dir,unsigned hz){
    using namespace std::chrono_literals;
    Options o;
    o.app=root;o.ir=ir;o.spv=root/"spv";o.shadow=256;o.extent={128,80};
    o.headless=o.validate=o.noCapture=o.exact=true;
    o.parallel=hz!=30;o.simulation=wire::SimulationMode::Fixed;
    o.fps=hz;o.rate=120;o.endSeconds=10;o.frames=displayCount(0,o.endSeconds,hz);
    auto name=std::to_string(hz);
    InputLog input(dir/(name+"-input.jsonl"));
    EventLog events(dir/(name+"-events.jsonl"));
    Jobs jobs(o.parallel?4:0);
    uint32_t used{},retired{},skips{};
    SceneRenderer renderer(d,o.extent,o.shadow);
    Session s(d,renderer,o,jobs);
    s.recording=&input;
    ensure(s.stream&&!s.realtime,"Expected a fixed GPU world");
    renderer.setTimingSink([&](const RenderTiming& t){
        ensure(t.frame==retired++&&t.draws&&t.views==2,"Lost a stereo submission during catch-up");
    });
    auto deliver=[&](EventLog::Delivery delivery){
        events.consume(s.shown.events,s.sequence,bool(s.shown.properties),s.shown.tick,delivery);
        ensure(!s.shown.events.missed,"Signal lost during catch-up");
    };
    Inputs in;
    auto advance=[&](double at){
        Measure m;m.frame=used;in.desktop.timestamp=at;
        auto state=s.advanceTo(in,m,at,false);
        ensure(state.raw&&state.time.tick==s.shown.tick,"Wrong simulation-only result");
        deliver({});
    };
    bool paused=false,resumed=false;
    double elapsed{};
    for(uint32_t i=0;i<o.frames;++i){
        const auto t=double(i)/hz;
        if(!paused&&t>.05){
            // When display and simulation do not coincide, advance the
            // writer alone to the sixth step before suspending the owner.
            if(s.shown.tick<6)advance(.05);
            ensure(s.shown.tick==6&&s.fixedWorld->completedTick()==6,"Gap did not start on step 6");
            auto start=Clock::now();
            std::this_thread::sleep_for(50ms);
            elapsed=millis(start);
            paused=true;
        }
        if(paused&&t<.1){++skips;continue;}
        if(paused&&!resumed){
            ensure(s.fixedWorld->completedTick()==6,"Advanced while suspended");
            advance(.1);
            ensure(s.shown.tick==12&&s.fixedWorld->completedTick()==12,"Wrong catch-up boundary");
            resumed=true;
        }
        auto slot=used%Frames;
        ensure(renderer.begin(slot),"Missing display slot");
        auto m=s.pipeline.begin(used,nullptr);
        m.presentation=used;m.sampleSeconds=m.displaySeconds=t;
        in.desktop.timestamp=t;
        auto draw=s.frame(StepWindow::sample(t,o.rate),in,m,1.6f,nullptr);
        ensure(draw.simulation&&m.tick==draw.physics.tick&&m.tick==timeTick(t,o.rate),
               "Display did not use the current fixed publication");
        deliver({used,false,true});
        ReadRequest read;read.id=used;read.version=m.version;read.seconds=t;
        s.submit(m,{},in,{slot,draw,{},read});
        ++used;
    }
    renderer.flush();
    Measure end;end.frame=used;
    s.advanceTo(in,end,o.endSeconds,true);
    deliver({.retiring=true});
    ensure(paused&&resumed&&used+skips==o.frames&&retired==used&&s.shown.tick==1200&&
           s.fixedWorld->completedTick()==1200,"Wrong number of completed frames or steps");
    std::cout<<"gap display_hz="<<hz<<" frames="<<retired<<" skipped="<<skips<<" start_tick=6 end_tick=12"
             <<" steps="<<s.shown.tick<<" stall_ms="<<elapsed<<'\n';
}
}
int main(int argc,char** argv)try{
    studio::ensure(argc==4,"Expected player root, program and output directory");
    studio::Device device;
    device.init({},true,UINT32_MAX,14);
    for(auto hz:{30u,60u,90u,144u})run(device,argv[1],argv[2],argv[3],hz);
    device.destroy();
    studio::ensure(!device.validationErrors&&!device.validationWarnings,"Catch-up validation diagnostics");
    return 0;
}catch(const std::exception& e){
    std::cerr<<"Catch-up: "<<e.what()<<'\n';
    return 1;
}
