// One producer, two presentation epochs, and an independent progressive
// consumer. The unavailable physics signal stays unsignalled through reset.
#include "TimelineGates.hpp"
#include "bridge/scene/OutputClock.hpp"
#include "runtime/Session.hpp"
#include <algorithm>
#include <array>
#include <future>
#include <iostream>
#include <thread>

namespace {
using namespace studio;
using namespace std::chrono_literals;

void exercise(Device& device,const fs::path& root,const fs::path& ir,const fs::path& dir,int workers){
    constexpr uint32_t count=84,cut=36,last=60;
    const bool peer=device.producerQueue()!=device.queue;
    Options o;
    o.headless=o.validate=o.profile=o.loop=true;
    o.parallel=workers>0;
    o.workers=workers;
    o.interpolatePhysics=o.fluid=o.pad=true;
    o.prepareLoop=peer;
    o.simulation=wire::SimulationMode::Realtime;
    o.app=root;o.spv=root/"spv";o.ir=ir;o.photos=dir;
    o.extent={320,180};o.shadow=256;
    o.fps=90;o.rate=120;o.photoHz=15;
    Jobs jobs(workers);
    gpu::test::Signal extra(device);
    const gpu::TimelinePoint withheld{extra.timeline,1};
    uint32_t retired{},replays{},reuses{},rejections{},postReset{};
    std::array<double,count> cost{};
    std::array<uint64_t,count> ticks{},versions{};
    CaptureConfig config;
    config.mode=CaptureMode::Realtime;
    config.directory=dir;
    config.deliveryTrace=dir/"writer.csv";
    Capture sink(config);
    SceneRenderer renderer(device,o.extent,o.shadow);
    renderer.setTimingSink([&](const RenderTiming& t){
        ensure(t.frame==retired++&&t.draws,"Missing or reordered display completion");
        if(auto source=t.deferred.version){
            auto f=source&PresentationId::frameMask;
            ensure(f<t.frame&&source==versions.at(f)&&f%6==0&&f!=6&&f!=12&&
                   t.deferred.next>t.deferred.first,"Replayed a cancelled or stale source");
            replays+=t.deferred.next==uint32_t(FrozenStage::Complete);
            postReset+=t.frame>=cut&&f<cut;
        }
        rejections+=t.deferred.rejected;
    });
    Session s(device,renderer,o,jobs);
    ensure(s.realtime&&s.stream,"Expected independent device producer");
    renderer.prepareCapture(false);
    renderer.snapshotBudget(2,384ull<<20);
    renderer.setCapture(&sink,true);
    renderer.pauseOutput(true);
    OutputClock consumer(o,s.sequence,renderer.captureStreams());
    s.realtime->start([&](const auto& step){return step.tick==3?withheld:gpu::TimelinePoint{};});

    gpu::test::DelayedQueue blocked{device};
    std::promise<void> resume;
    std::future<bool> watchdog;
    uint64_t heldVersion{},pinned{},stallRetired{},limitBytes{};
    auto anchor=Clock::now();
    for(uint32_t i=0;i<count;++i){
        const uint32_t local=i<cut?i:i-cut;
        if(i==4){
            const auto until=Clock::now()+5s;
            while(s.stream->latest()->state.tick<3){
                ensure(Clock::now()<until,"No producer waiting at the withheld signal");
                std::this_thread::sleep_for(100us);
            }
        }
        if(i==cut){
            s.reset();
            consumer.seek(0);
            const auto frozen=renderer.snapshotBudget();
            ensure(withheld.query(device.dev)==VK_NOT_READY&&s.epoch==2&&s.shown.tick==0&&
                   frozen.live&&frozen.reserved&&!s.stream->stats().pressure,
                   "Reset waited for a future publication or invalidated an independent snapshot");
            renderer.pauseOutput(false);
            anchor=Clock::now();
        }
        std::this_thread::sleep_until(anchor+std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(double(local)/o.fps)));
        const auto start=Clock::now();
        const auto slot=i%Frames;
        const auto prior=renderer.outputStats();
        ensure(renderer.begin(slot),"Missing display slot");
        if(i==7){
            const auto now=renderer.outputStats();
            const auto held=renderer.snapshotBudget().reserved;
            ensure(now.notReady>prior.notReady&&held&&renderer.cancelOutput(versions[6])&&
                   !renderer.cancelOutput(versions[6])&&renderer.snapshotBudget().reserved==held,
                   "A pending copy was reused or a zero-time poll blocked");
            resume.set_value();
            ensure(watchdog.get(),"Foreground waited for pending graphics with a free slot");
        }
        if(i==20){
            const auto held=renderer.snapshotBudget().reserved;
            ensure(renderer.cancelOutput(versions[12])&&!renderer.cancelOutput(versions[12])&&
                   renderer.snapshotBudget().reserved<held,"Ready cancellation leaked storage");
            renderer.pauseOutput(false);
        }
        if(i==30)renderer.pauseOutput(true);
        if(i==last)o.noCapture=true;

        const double t=double(local)/o.fps;
        FrameCost costs;
        auto m=s.pipeline.begin(i,&costs);
        m.presentation=i;m.sampleSeconds=m.displaySeconds=t;
        Inputs input;
        input.desktop.timestamp=t;
        auto draw=s.frame(StepWindow::sample(t,o.rate),input,m,16.f/9.f,nullptr);
        ticks[i]=m.tick;versions[i]=m.version;
        ensure(m.version==PresentationId::pack(s.epoch,i)&&draw.simulation&&m.tick==draw.physics.tick&&
               draw.simulation->sequence==costs.simulation.sequence&&draw.simulation->queue==device.producerQueue(),
               "Display mixed producer identities");
        if(i>=5&&i<cut){
            if(!heldVersion)heldVersion=costs.simulation.sequence;
            ensure(m.tick==2&&heldVersion==costs.simulation.sequence&&withheld.query(device.dev)==VK_NOT_READY,
                   "Unready physics escaped to a consumer");
            reuses+=costs.simulation.reused;
        }
        if(i==cut)ensure(!m.tick,"Old input or receipt survived reset");
        bool key{},action{};
        auto request=consumer.sample(m,s.eval.scene.output,false,false,{key,action,false});
        ensure(request.photo==(i<last&&i%6==0)&&(!request.photo||request.timing.physicsTick==m.tick),
               "A queued consumer changed cadence or tick");
        if(i==6){
            // Slot 7 stays available. A synchronous wait for slot 6 would
            // deadlock here without the watchdog.
            blocked.hold();
            watchdog=std::async(std::launch::async,[&]{
                auto result=resume.get_future().wait_for(3s);
                STUDIO_VK(blocked.release());
                return result==std::future_status::ready;
            });
        }
        s.shown.events.count=0;
        s.submit(m,{},input,{slot,draw,{},request});
        cost[i]=millis(start);
        if(i==cut-1)stallRetired=retired;
        if(i<cut){
            // The producer is parked at the additional signal from tick 3.
            if(i>=5)pinned=std::max(pinned,uint64_t(s.stream->stats().pinned));
        }
        auto f=renderer.snapshotBudget();
        limitBytes=std::max(limitBytes,f.reserved);
        ensure(f.reserved<=f.limit&&f.live<=f.capacity,"Consumer exceeded its hard memory limit");
        if(i==18)ensure(f.rejected==1&&!f.submissions,"Paused saturation did not reject the third snapshot");
        if(request.photo)std::cout<<"sample frame="<<i<<" version="<<m.version<<" tick="<<m.tick<<'\n';
    }
    s.stopRealtime();
    renderer.flush();
    renderer.finishCapture();
    s.finishLoop();
    renderer.setCapture(nullptr);
    sink.finish();
    auto q=renderer.outputStats();
    auto f=renderer.snapshotBudget();
    auto files=sink.stats();
    auto live=s.stream->stats();
    ensure(reuses>=cut-6&&stallRetired>=cut-Frames&&retired==count&&ticks.back()>4&&
           !live.pinned&&!live.pressure&&pinned<=2*(Frames+1)&&!consumer.skipped,"Slow consumer starved foreground");
    ensure(f.cancelled==2&&f.rejected==rejections&&f.captured+f.rejected==consumer.requests&&
           f.drawn==replays&&f.measured==f.submissions&&!f.tailSubmissions&&!f.undelivered&&
           postReset&&q.notReady&&q.earlyFrames&&!f.live&&!f.reserved&&limitBytes==f.peak&&
           !q.heldBytes&&!q.pending,"Incomplete progressive retirement");
    ensure(files.written==replays&&files.dropped==f.rejected&&files.submitted+f.cancelled==consumer.requests&&
           !files.failed&&!files.invalid&&!files.manifestErrors,"Mismatched writer accounting");
    std::ranges::sort(cost);
    std::cout<<"PASS consumers peer="<<peer<<" workers="<<workers<<" actors="<<s.cast.members.size()<<" displays="<<retired<<" withheld="<<reuses
             <<" retired_before_reset="<<stallRetired<<" peak_pinned="<<pinned<<" cross_epoch="<<postReset
             <<" peak_held="<<limitBytes<<" written="<<files.written<<" rejected="<<f.rejected
             <<" cancelled="<<f.cancelled<<" polls="<<q.polls<<" pending_polls="<<q.notReady
             <<" early="<<q.earlyFrames<<" host_p95_ms="<<cost[79]<<" host_max_ms="<<cost.back()<<'\n';
}
}

int main(int argc,char** argv)try{
    if(argc!=5&&argc!=6)throw std::invalid_argument("Expected content root, program, capture directory, queue and optional workers");
    const int workers=argc==6?std::stoi(argv[5]):4;
    studio::ensure(workers==0||workers==4,"Invalid worker count");
    const bool peer=std::string_view(argv[4])=="peer";
    studio::Device device;
    device.init({},true,UINT32_MAX,14,false,peer);
    if(peer&&device.producerQueue()==device.queue){
        device.destroy();
        return 77;
    }
    exercise(device,argv[1],argv[2],argv[3],workers);
    device.destroy();
    studio::ensure(!device.validationErrors&&!device.validationWarnings,"Consumer validation diagnostics");
    return 0;
}catch(const std::exception& e){
    std::cerr<<"FAIL "<<e.what()<<'\n';
    return 1;
}
