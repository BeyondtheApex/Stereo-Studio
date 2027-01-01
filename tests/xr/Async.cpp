// Real multiview rendering through the private OpenXR loader. The two
// deliberately stalled solver steps are local to this test executable.
#include "runtime/Session.hpp"
#include "runtime/Playback.hpp"
#include "xr/XrHost.hpp"
#include "host/Outputs.hpp"
#include "../gpu/QueueGate.hpp"
#include <optional>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <semaphore>
#include <thread>

namespace {
using namespace studio;
using namespace std::chrono_literals;

struct Gate {
    std::atomic<uint64_t> entered{};
    std::binary_semaphore allow{0};
    gpu::TimelinePoint visit(const RealtimeSimulation::Step& step){
        if(step.tick==1||step.tick==4){
            entered.store(step.tick);
            const auto limit=Clock::now()+6s;
            while(!step.stop.stop_requested()){
                if(allow.try_acquire_for(2ms))break;
                ensure(Clock::now()<limit,"XR main loop joined a stalled solver");
            }
        }
        return {};
    }
    void wait(uint64_t tick){
        const auto limit=Clock::now()+4s;
        while(entered.load()!=tick){
            ensure(Clock::now()<limit,"Independent solver never entered the expected step");
            std::this_thread::sleep_for(1ms);
        }
    }
};

void check(Device& device,XrHost& xr,const fs::path& root){
    Options opt;
    opt.headless=opt.xr=opt.validate=opt.noCapture=opt.profile=opt.interpolatePhysics=true;
    opt.simulation=wire::SimulationMode::Auto;
    opt.rate=120;
    opt.app=root;
    opt.ir=root/"authoring/studio.ir.json";
    opt.spv=root/"spv";
    opt.extent=xr.extent();
    Jobs jobs{2};
    Gate gate;
    uint64_t retired=0;
    SceneRenderer renderer(device,opt.extent,512);
    renderer.setOutputs({host::projectionOutput(xr)});
    renderer.setTimingSink([&](const RenderTiming& timing){
        ensure(timing.draws>0&&timing.views==2&&timing.batches==1,"XR did not retire a single stereo group");
        ++retired;
    });
    Session s(device,renderer,opt,jobs);
    ensure(s.streaming()&&s.realtime&&s.solver,"Automatic XR playback lacks an independent world");
    s.realtime->start([&](const auto& step){return gate.visit(step);});
    ControllerFeed controls;
    PlaybackClock playback(PlaybackPlan::resolve(opt),{},s.sequence,Clock::now());
    int64_t begin{},lastPrediction{};
    uint64_t frame{},revision{},changes{},blocked{},skipped{},recovered{},lastTick{},lastVersion{};
    double worst{};
    for(uint32_t poll=1;poll<=28;++poll){
        // Hold graphics *before* tracking, through the actual stereo submit.
        // Release before the mock compositor reads the pixels. Its synchronous
        // readback is a test oracle and cannot represent a headset's latency.
        std::optional<gpu::test::QueueGate> queue;
        if(poll==5||poll==12||poll==23)queue.emplace(device).hold();
        StereoView views;
        const auto active=xr.begin(views);
        const auto prediction=xr.predictedTimeNs();
        ensure(prediction>lastPrediction,"XR prediction stopped");
        lastPrediction=prediction;
        if(!begin)begin=prediction;
        controls.observe(xr.controller(ControllerSide::Left),xr.controller(ControllerSide::Right));
        ensure(active==(poll!=9&&poll!=10),"Invalid mock XR render decision");
        if(!active){
            s.suspend();playback.suspend(Clock::now());
            ++skipped;
            continue;
        }
        if(revision!=xr.trackingRevision()){
            if(frame)++changes;
            revision=xr.trackingRevision();
            s.historyCut=true;
        }
        const auto slot=uint32_t(frame%Frames);
        ensure(renderer.begin(slot),"Cannot prepare XR slot");
        FrameCost costs;
        auto m=s.pipeline.begin(frame,&costs);
        Inputs inputs;
        const auto point=playback.admit(Clock::now(),false,s.sequence.duration,{prediction,xr.predictedPeriodNs()});
        point.stamp(m);
        const auto t=inputs.desktop.timestamp=point.time.at;
        ensure(std::abs(t-double(prediction-begin)*1.e-9)<1.e-10&&m.predictedNs==prediction&&
               m.presentation==frame&&point.present&&!point.wrapped,"XR gap or sample drift");
        controls.sample(inputs,t);
        if(queue){
            const auto& left=controls.data(true);
            const auto& right=controls.data(false);
            ensure(left.predictedDisplayNs==prediction&&right.predictedDisplayNs==prediction&&
                   left.tracked&&right.tracked&&inputs.left.position==left.position&&
                   inputs.controller.position==right.position&&inputs.controller.timestamp==t&&inputs.left.timestamp==t,
                   "Queued graphics lost the current XR hand poses");
        }
        auto draw=s.frame(point.time,inputs,m,
                          float(opt.extent.width)/float(opt.extent.height),&views);
        const auto limit=timeTick(t,opt.rate);
        ensure(costs.realtime.active&&draw.simulation&&draw.simulation->owns(draw.physics)&&
               draw.physics.tick==m.tick&&m.tick==s.shown.tick&&m.tick<=limit&&m.tick>=lastTick&&
               costs.simulation.sequence==draw.simulation->sequence&&costs.realtime.lag==limit-m.tick&&
               draw.version==((uint64_t(s.epoch)<<40)|frame),"XR and solver clocks disagree");
        ensure(costs.realtime.selection!=uint32_t(RealtimeSimulation::Result::Future),
               "Solver passed the predicted XR display clock");
        if(poll<=7)ensure(!m.tick,"The first gated tick reached XR");
        if(poll>7&&poll<=16)ensure(m.tick==3,"XR did not preserve the last complete snapshot");
        if((poll>=2&&poll<=7)||(poll>=11&&poll<=16)){
            ensure(lastVersion==draw.simulation->sequence&&costs.simulation.reused&&
                   gate.entered.load()==(poll<=7?1:4),"Stale XR input or receipt escaped a stall");
            ++blocked;
        }
        if(poll>16&&m.tick>3)++recovered;
        lastVersion=draw.simulation->sequence;
        lastTick=m.tick;
        s.shown.events.count=0;
        ReadRequest request;
        request.version=draw.version;
        const auto prior=device.latest();
        s.submit(m,playback.forecast(),inputs,{slot,draw,{},request});
        if(queue){
            const auto submitted=device.submittedPoint();
            queue->afterSubmit();
            ensure(submitted.value>prior&&device.wait(submitted,0)==VK_TIMEOUT,
                   "Expected a pending graphics submission");
            queue->release();
            std::printf("xr_pending poll=%u prediction=%lld left=%llu right=%llu timeline=%llu\n",
                        poll,(long long)prediction,(unsigned long long)controls.data(true).sequence,
                        (unsigned long long)controls.data(false).sequence,(unsigned long long)submitted.value);
        }
        xr.end(true);
        ensure(!s.pipeline.ready(),"XR recorded a join receipt");
        worst=std::max(worst,costs.realtime.acquireMs);
        std::printf("xr_live poll=%u frame=%llu prediction=%lld tick=%llu sequence=%llu revision=%llu lag=%llu\n",
                    poll,(unsigned long long)frame,(long long)prediction,(unsigned long long)m.tick,
                    (unsigned long long)lastVersion,(unsigned long long)revision,(unsigned long long)costs.realtime.lag);
        playback.submitted();++frame;
        // Only test orchestration waits, outside the frame. During each
        // stall the writer cannot advance until xrEndFrame has returned.
        if(poll==1)gate.wait(1);
        if(poll==7){gate.allow.release();gate.wait(4);}
        if(poll==16)gate.allow.release();
    }
    s.stopRealtime();
    renderer.flush();
    ensure(frame==26&&frame==retired&&blocked==12&&skipped==2&&recovered>0&&changes>=2&&
           !s.physicsStats().errors&&!s.shown.events.missed,"Missing XR recovery, tracking change or retirement");
    std::printf("xr_async frames=26 stalls=12 empty=2 recovered=%llu changes=%llu max_acquire_ms=%.5f\n",
                (unsigned long long)recovered,(unsigned long long)changes,worst);
}
}

int main(int argc,char** argv)try{
    using namespace studio;
    ensure(argc==1&&std::getenv("XR_RUNTIME_JSON")&&std::getenv("STUDIO_TEST_XR_APP_HANDS")&&
           std::getenv("STUDIO_TEST_XR_ASYNC")&&std::getenv("STUDIO_TEST_XR_RELEASED"),
           "Use tests/xr/check_async.py with the private mock runtime");
    Device device;
    XrHost xr;
    xr.init();
    device.init(studio::host::bootstrap({},&xr),true,UINT32_MAX,14);
    xr.attach(device);
    check(device,xr,fs::canonical(argv[0]).parent_path());
    xr.detach();
    device.destroy();
    ensure(!device.validationErrors&&!device.validationWarnings,"XR validation reported a problem");
    return 0;
}catch(const std::exception& ex){
    std::fprintf(stderr,"XR async error: %s\n",ex.what());
    return 1;
}
