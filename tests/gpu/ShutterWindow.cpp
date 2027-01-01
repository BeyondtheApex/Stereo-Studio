// Use the studio player input, camera clock, world, swapchain and writer.
// The only synthetic source is the SDL event sequence inside a hidden window.
#define SDL_MAIN_HANDLED
#include "runtime/StudioSource.hpp"
#include "Window.hpp"
#include "host/Outputs.hpp"
#include "bridge/scene/OutputClock.hpp"
#include "host/Preview.hpp"
#include "runtime/Session.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iostream>
#include <utility>
#include <nlohmann/json.hpp>
#include <string_view>

namespace {
using namespace studio;
constexpr VkExtent2D size{320,180};
constexpr size_t plane=4u*size.width*size.height;
constexpr uint32_t trigger=6,change=8,moved=24,resume=30,frames=36;

void key(SDL_Window* window,SDL_Keycode code,bool down=true,bool repeat=false){
    SDL_Event e{};
    e.type=down?SDL_EVENT_KEY_DOWN:SDL_EVENT_KEY_UP;
    e.key.windowID=SDL_GetWindowID(window);
    e.key.timestamp=SDL_GetTicksNS();
    e.key.key=code;e.key.down=down;e.key.repeat=repeat;
    ensure(SDL_PushEvent(&e),"SDL rejected a key transition");
}

void moveHand(SDL_Window* window){
    SDL_Event e{};
    e.type=SDL_EVENT_MOUSE_MOTION;
    e.motion.timestamp=SDL_GetTicksNS();
    e.motion.windowID=SDL_GetWindowID(window);
    e.motion.state=SDL_BUTTON_LMASK;
    e.motion.xrel=14;e.motion.yrel=-8;
    ensure(SDL_PushEvent(&e),"SDL rejected a hand transition");
}

// The readbacks below are test oracles only. They refer to the exact same
// frame as the deferred request, without retaining any simulation slot.
struct Evidence {
    Buffer pair,center,window,linear;
    std::array<OutputRead,4> reads;
    CaptureFrame sample;
    glm::vec3 palm{};
    void request(const wire::OutputPlan& plan,ReadRequest& r,const Measure& m){
        auto target=[&](std::string_view name){
            auto it=std::ranges::find(plan.targets,name,&wire::OutputTarget::name);
            ensure(it!=plan.targets.end(),"Missing studio output");
            return uint32_t(it-plan.targets.begin());
        };
        reads={{{target("pair"),&pair},{target("orbit"),&center},
                {target("desktop"),&window},{target("record"),&linear}}};
        r.outputs=reads;
        sample.id=r.id;sample.version=r.version;sample.timeSeconds=r.seconds;
        sample.width=size.width;sample.height=size.height;
        sample.layers=1;sample.eye=CaptureEye::Mono;
        sample.outputs=r.options;sample.timing=r.timing;
        palm=m.palm;
    }

    void check(const Present& surface,bool tripod){
        for(auto& read:reads)read.destination->invalidate();
        ensure(window.bytes==plane&&pair.bytes==2*plane&&center.bytes==plane&&linear.bytes==2*plane,
               "Invalid bound image sizes");
        auto* left=static_cast<const uint8_t*>(pair.mapped);
        auto* orbit=static_cast<const uint8_t*>(center.mapped);
        auto* actual=static_cast<const uint8_t*>(window.mapped);
        ensure(std::memcmp(left,left+plane,plane)&&std::memcmp(left,orbit,plane),"Indistinguishable views");
        const bool bgra=surface.format==VK_FORMAT_B8G8R8A8_UNORM||surface.format==VK_FORMAT_B8G8R8A8_SRGB;
        const bool srgb=surface.format==VK_FORMAT_B8G8R8A8_SRGB||surface.format==VK_FORMAT_R8G8B8A8_SRGB;
        const auto* expected=tripod?orbit:left;
        // A hardware sRGB attachment may round by one code during conversion.
        for(size_t i=0;i<plane;i+=4)for(int c=0;c<3;++c)
            ensure(std::abs(int(actual[i+(bgra?2-c:c)])-int(expected[i+c]))<=int(srgb),
                   "Swapchain did not match the selected output");
        sample.rgba={static_cast<const uint16_t*>(linear.mapped),plane};
    }
};

// Exercise one or more SDL transitions per displayed observation. Keep the
// regular input log as the oracle for every fixed input actually sent to PhysX.
void desktop(Device& device,Present& surface,const fs::path& root,const fs::path& file){
    Options options;
    options.simulation=wire::SimulationMode::Fixed;
    options.validate=true;options.headless=false;
    options.rate=120;options.fps=90;
    options.app=root;options.extent=size;options.shadow=256;
    options.spv=root/"spv";options.ir=root/"authoring/studio.ir.json";
    Jobs jobs(2);
    auto* window=surface.window;
    surface.vsync=false;
    ensure(surface.resize(),"Desktop swapchain unavailable");
    SceneRenderer renderer(device,size,options.shadow);
    renderer.setOutputs({host::windowOutput(surface)});
    host::InputWindow inputWindow{&surface,SDL_GetWindowID(window),false,true};
    Preview preview({&inputWindow,1},options);
    Session session(device,renderer,options,jobs);
    ensure(session.stream&&session.cfg.enableHand,"Desktop workload needs hand physics");
    uint64_t frame{},latched{};
    {
        InputLog log(file);
        session.recording=&log;
        auto display=[&](double ticks){
            preview.poll(session.epoch);
            if(std::exchange(preview.reset,false))session.reset();
            const auto slot=uint32_t(frame%Frames);
            ensure(preview.begin(renderer,slot),"Unexpected blocked desktop");
            Inputs input;
            preview.sample(input,session.epoch);
            const auto t=input.desktop.timestamp=ticks/options.rate;
            FrameCost costs;
            auto m=session.pipeline.begin(frame,&costs);
            m.sampleSeconds=m.displaySeconds=t;
            m.presentation=frame++;
            auto draw=session.frame(StepWindow::sample(t,options.rate),input,m,16.f/9.f,nullptr);
            ensure(m.owner==uint32_t(Owner::Desktop)&&m.grip&&m.tick==uint64_t(ticks)&&
                   draw.simulation&&draw.simulation->state.tick==m.tick,
                   "A fixed release changed immediate presentation or simulation time");
            latched+=costs.controls.released;
            session.shown.events.count=0;
            ReadRequest request;
            request.version=m.version;
            session.submit(m,{},input,{slot,draw,preview.viewport(),request});
        };
        auto pulse=[&]{key(window,SDLK_G,false);key(window,SDLK_G);};
        key(window,SDLK_H);key(window,SDLK_G);
        display(0);display(1);
        pulse();display(2);display(3);
        pulse();display(3.25);display(5.25); // zero steps, then two steps
        key(window,SDLK_SPACE);pulse();display(5.25);
        ensure(options.paused,"Paused input not exercised");
        key(window,SDLK_SPACE);display(6);display(7);
        key(window,SDLK_G,false);
        preview.poll(session.epoch);
        preview.windowBlocked=true;
        ensure(!preview.begin(renderer,uint32_t(frame%Frames)),"Input was consumed during suspension");
        preview.windowBlocked=false;
        key(window,SDLK_G);display(8);display(9);
        key(window,SDLK_H);key(window,SDLK_H);display(10);display(11);
        key(window,SDLK_0);key(window,SDLK_H);key(window,SDLK_G);display(12);display(13);
        pulse();key(window,SDLK_HOME);display(0);display(1);
        session.recording=nullptr;
    }
    renderer.flush();
    std::ifstream log(file);
    std::string line;
    unsigned seen{};
    while(std::getline(log,line)){
        const auto record=nlohmann::json::parse(line);
        const auto& right=record.at("right");
        const auto tick=seen<13?seen+1:1;
        ensure(record.at("kind")=="fixed_input"&&record.at("epoch")==1+seen/13&&record.at("tick")==tick&&
               right.at("owner").get<std::string>()==ownerNames[uint32_t(Owner::Desktop)]&&!right.at("cancelled").get<bool>(),
               "Desktop release reached the wrong tick or owner");
        if(right.at("grip").get<bool>()!=bool(tick%2))
            throw std::runtime_error("Desktop release lost or repeated at fixed tick "+std::to_string(tick));
        ++seen;
    }
    ensure(seen==14&&session.shown.totals.steps==seen&&frame==17&&latched==6&&!session.stream->stats().pinned,
           "Unexpected release count or unretired publication");
    std::cout<<"desktop frames="<<frame<<" steps="<<seen<<" releases="<<latched<<'\n';
}

void run(Device& device,Present& surface,const fs::path& root,const fs::path& cases,const fs::path& out,bool progressive){
    Options options;
    options.simulation=wire::SimulationMode::Fixed;
    options.validate=true;
    options.rate=120;options.fps=90;
    options.app=root;options.extent=size;options.shadow=256;
    options.spv=root/"spv";options.ir=cases/(progressive?"scheduled-left.ir.json":"shutter-left.ir.json");
    Jobs jobs(4);
    auto* window=surface.window;
    surface.vsync=false;
    ensure(surface.resize()&&surface.size.width==size.width&&surface.size.height==size.height,
           "Unexpected SDL swapchain extent");

    Capture camera({.directory=out/"delayed"});
    Capture oracle({.directory=out/"oracle",.mode=CaptureMode::Exact});
    Evidence first,last;
    uint64_t retired{},peakPinned{},world{};
    SceneRenderer renderer(device,size,options.shadow);
    renderer.setOutputs({host::windowOutput(surface)});
    renderer.setCapture(&camera);
    if(progressive)renderer.snapshotBudget(2,192u<<20);
    renderer.pauseOutput(true);
    renderer.setTimingSink([&](const RenderTiming& t){
        const uint32_t oracleView=progressive&&(t.frame==trigger||t.frame==moved);
        ensure(t.frame==retired++&&t.views==3+oracleView&&t.batches==2+oracleView,
               "Incomplete or duplicated display submission");
    });
    host::InputWindow inputWindow{&surface,SDL_GetWindowID(window),false,true};
    Preview preview({&inputWindow,1},options);
    Session session(device,renderer,options,jobs);
    ensure(session.stream&&session.solver,"Studio physics was not loaded");
    const auto* solver=session.solver;
    const auto epoch=session.epoch;
    OutputClock clock(options,session.sequence);
    ensure(!clock.scheduled&&!clock.merge,"A manual-only take inherited a periodic trigger");

    // The first shutter survives both edits. Cancel two later requests,
    // one in flight and one after its independent GPU snapshot is ready.
    constexpr uint32_t abandon=9,withdraw=13,release=withdraw+Frames+1;
    for(uint32_t i=0;i<frames;++i){
        const bool shutter=i==trigger||(progressive&&(i==abandon||i==withdraw));
        if(i==1)key(window,SDLK_H);
        if(shutter)key(window,SDLK_S);
        if(i==trigger+1){
            key(window,SDLK_S,true,true); // Held keys must not retrigger.
            key(window,SDLK_G);
        }
        if(i==trigger+2||(progressive&&(i==abandon+1||i==withdraw+1)))key(window,SDLK_S,false);
        if(i>trigger&&i<=18)moveHand(window);
        if(i==20)key(window,SDLK_G,false);
        preview.poll(session.epoch);
        ensure(!preview.exit&&preview.shot==shutter,"Unexpected keyboard shutter");
        if(i==change||(progressive&&i==change+3)){
            const auto path=cases/(progressive?"scheduled-tripod.ir.json":"shutter-tripod.ir.json");
            auto replacement=Program::read(path);
            if(i!=change){
                // The existing test module disables the camera's shadow pass.
                // Its retained shutter must still use the old scene settings.
                auto next=StudioSource::exportDocument(replacement);
                next["outputs"]["pipelines"][2]["nodes"]=StudioSource::exportDocument(Program::read(cases/"algorithm-tone.ir.json")).at("nodes");
                replacement=Program::decode(path,next.dump());
            }
            auto candidate=entities::Candidate::build(path,replacement,session.imports());
            const auto oldTick=session.shown.tick;
            const auto oldRetired=retired;
            ensure(session.edit(replacement,candidate.get()).outputs,"Window edit rebuilt the world");
            ensure(session.solver==solver&&session.shown.tick==oldTick&&session.epoch==epoch&&retired==oldRetired,
                   "A binding edit reset physics or drained outstanding frames");
        }
        if(i==resume)renderer.pauseOutput(false);
        const auto slot=i%Frames;
        ensure(renderer.begin(slot),"Presentation slot unavailable");
        const auto t=double(i)/options.fps;
        Inputs input;
        preview.sample(input,session.epoch);
        input.desktop.timestamp=t;
        Measure m;
        m.frame=m.presentation=i;m.displaySeconds=m.sampleSeconds=t;
        auto draw=session.frame(StepWindow::sample(t,options.rate),input,m,16.f/9.f,nullptr);
        ensure(draw.simulation&&session.shown.tick==timeTick(t,options.rate)&&draw.physics.tick==session.shown.tick&&
               m.version==((epoch<<40)|i),"Advancing the displays changed simulation time");
        if(!world)world=draw.simulation->world;
        ensure(world==draw.simulation->world&&draw.simulation->world,"Output lost the original world");
        if(i>=1)ensure(m.owner==uint32_t(Owner::Desktop),"The foreground lost hand control");
        auto request=clock.sample(m,session.eval.scene.output,i+1==frames,false,
                                  {preview.shot,session.shown.feedback.capture,preview.recording});
        ensure(request.photo==shutter&&!preview.shot,"Missing or repeated event request");
        if(i==trigger)first.request(*session.eval.graph.outputs,request,m);
        if(i==moved)last.request(*session.eval.graph.outputs,request,m);
        session.shown.events.count=0;
        session.submit(m,{},input,{slot,draw,preview.viewport(),request});
        if(progressive&&(i==abandon||i==release)){
            const auto version=(epoch<<40)|(i==abandon?abandon:withdraw);
            const auto held=renderer.snapshotBudget().reserved;
            ensure(renderer.cancelOutput(version)&&!renderer.cancelOutput(version),"Version cancellation was not unique");
            ensure((renderer.snapshotBudget().reserved==held)==(i==abandon),
                   "Cancellation did not respect snapshot retirement");
        }
        if(i>=trigger&&i<resume){
            const auto q=renderer.outputStats();
            if(progressive){
                const auto staged=renderer.snapshotBudget();
                const auto extra=(i>=abandon&&i<abandon+Frames)||(i>=withdraw&&i<release);
                ensure(staged.captured==1u+(i>=abandon)+(i>=withdraw)&&staged.live==1u+extra&&staged.reserved&&
                       !staged.submissions&&!q.pending&&!q.heldBytes&&!camera.stats().accepted,
                       "Paused shutter prematurely drew the camera or held a writer slot");
            }else ensure(!camera.stats().accepted&&q.pending==1&&q.heldBytes==2*plane,
                         "Recording changed before the consumer resumed");
        }
        if(i==resume){
            if(progressive)ensure(renderer.snapshotBudget().submissions==1,"Resume lost the first scheduled pass");
            else ensure(renderer.outputStats().accepted==1,"Resume failed to hand off the shutter");
        }
        auto pins=session.stream->stats().pinned;
        ensure(pins<=Frames,"A paused encoder pinned old simulation output");
        peakPinned=std::max(peakPinned,uint64_t(pins));
    }
    renderer.flush();
    renderer.finishCapture();
    session.finishLoop();
    renderer.setCapture(nullptr);
    camera.finish();
    const auto q=renderer.outputStats();
    ensure(retired==frames&&session.shown.totals.steps==timeTick(double(frames-1)/options.fps,options.rate)&&
           !session.stream->stats().pinned,"A camera requested extra simulation work or leaked a physical slot");
    const auto frozen=renderer.snapshotBudget();
    const auto lag=progressive?frozen.maxLag:q.maxLagFrames;
    if(progressive)ensure(frozen.cancelled==2&&!frozen.rejected&&frozen.stages==3&&frozen.tailSubmissions==1&&frozen.drawn==1&&frozen.measured&&
                          frozen.paused&&!frozen.live&&!frozen.reserved,"Invalid camera recovery after rebinding");
    const auto count=progressive?3u:1u;
    ensure(clock.requests==count&&clock.keyPresses==count&&lag==(progressive?frames-1-trigger:resume-trigger)&&q.peakPending==1&&
           q.maxSampleLagFrames==lag&&!q.pending&&!q.heldBytes&&q.accepted==1&&camera.stats().written==1,"Incorrect shutter accounting");
    first.check(surface,false);last.check(surface,true);
    const auto travel=glm::distance(first.palm,last.palm);
    ensure(travel>.02f&&std::memcmp(first.linear.mapped,last.linear.mapped,2*plane),"The character did not move");
    ensure(oracle.submit(first.sample)==CaptureResult::Accepted,"Immediate sample rejected");
    oracle.finish();
    ensure(oracle.stats().written==1,"Reference shutter was not written");
    std::cout<<"joint frames="<<retired<<" steps="<<session.shown.totals.steps<<" trigger="<<trigger<<" lag="<<lag
             <<" peak_pinned="<<peakPinned<<" peak_bytes="<<q.peakHeldBytes<<" palm_m="<<travel<<'\n';
}
} // namespace

int main(int argc,char** argv)try{
    using namespace studio;
    const bool progressive=argc==5&&std::string_view(argv[4])=="--progressive";
    ensure(argc==4||progressive,"Expected app bin, GPU cases and an output folder");
    gpu::test::Window display;
    Device device;
    {
        Present surface(device,display.window);
        device.init(studio::host::bootstrap({&surface}),true,UINT32_MAX,14);
        const std::string_view mode(argv[2]);
        if(mode=="--desktop")
            desktop(device,surface,argv[1],argv[3]);
        else run(device,surface,argv[1],argv[2],argv[3],progressive);
    }
    device.destroy();
    ensure(!device.validationErrors&&!device.validationWarnings,"Vulkan synchronization or API diagnostics");
    return 0;
}catch(const std::exception& e){
    std::cerr<<e.what()<<'\n';
    return 1;
}
