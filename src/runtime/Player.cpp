#define SDL_MAIN_HANDLED
#include "host/Preview.hpp"
#include "xr/Frame.hpp"
#include "host/Desktop.hpp"
#include "host/RenderProgram.hpp"
#include "host/LaunchEvents.hpp"
#include "core/Document.hpp"
#include "runtime/Player.hpp"
#include "runtime/Session.hpp"
#include "runtime/control/Endpoint.hpp"
#include "bridge/scene/OutputClock.hpp"
#include "runtime/Playback.hpp"
#include "runtime/Compute.hpp"
#include "contracts/generated/OutputsJson.hpp"
#include <nlohmann/json.hpp>
#include "runtime/Metrics.hpp"
#include "runtime/HostInterval.hpp"
#include "runtime/Probes.hpp"
#include "runtime/ActorLog.hpp"
#include "runtime/ViewLog.hpp"
#include "runtime/PalmAudit.hpp"
#include "runtime/LimbAudit.hpp"
#include "runtime/MeshAudit.hpp"
#include "runtime/FingerAudit.hpp"
#include "runtime/Interaction.hpp"
#include "runtime/jobs/ProgramReload.hpp"
#include <thread>
#include <utility>
#include <variant>

namespace studio {
namespace {
// Only the file consumers participate in the application's shutter clock.
// The built-in capture action remains available without a project source.
void checkSceneEvents(const Options& o,const wire::OutputPlan* plan){
    std::vector<std::string> names;
    if(plan)for(const auto& pipeline:plan->pipelines){
        if(!pipeline.schedule||!pipeline.schedule->event)continue;
        const auto& event=*pipeline.schedule->event;
        if(event==wire::ActionNames[size_t(wire::Action::capture)])continue;
        ensure(o.eventSources,"Unbound scene output event "+event);
        const bool file=std::ranges::any_of(plan->bindings,[&](const auto& binding){
            return binding.pipeline==pipeline.name&&std::ranges::any_of(plan->targets,[&](const auto& target){
                return target.name==binding.target&&target.kind==wire::TargetKind::Encoder;
            });
        });
        ensure(file,"No file consumer for scene event "+event);
        if(std::ranges::find(names,event)==names.end())names.push_back(event);
    }
    host::checkLaunchEvents(o,names,"scene");
}
} // namespace
// VMA owns rendering and character storage. The SDK manages its own heaps.
static void reportMemory(const Device& gpu,const char* point){
    VkPhysicalDeviceMemoryProperties mem{};
    vkGetPhysicalDeviceMemoryProperties(gpu.gpu,&mem);
    std::array<VmaBudget,VK_MAX_MEMORY_HEAPS> heaps{};
    vmaGetHeapBudgets(gpu.allocator,heaps.data());
    uint64_t live{},blocks{},deviceLocal{},objects{};
    for(uint32_t i=0;i<mem.memoryHeapCount;++i){
        const auto& s=heaps[i].statistics;
        live+=s.allocationBytes;blocks+=s.blockBytes;objects+=s.allocationCount;
        if(mem.memoryHeaps[i].flags&VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)deviceLocal+=s.allocationBytes;
    }
    std::cout<<"vma point="<<point<<" allocations="<<objects<<" allocation_bytes="<<live
             <<" local_bytes="<<deviceLocal<<" block_bytes="<<blocks<<"\n";
}
using Document=std::variant<Program,wire::ComputePlan,host::RenderProgram>;
struct AdmissionCost {
    Clock::time_point begin,read,parsed,typed;
    size_t bytes{};
};
static Document admit(Options& o,const LaunchRequest& request,bool report,PlayerHost host,AdmissionCost& cost){
    cost.begin=Clock::now();
    auto input=core::Document::read(o.ir,core::Document::limit,o.watch&&!o.foregroundAssets,[&](size_t bytes){
        cost.bytes=bytes;cost.read=Clock::now();
    });
    cost.parsed=Clock::now();
    const auto& document=input.root();
    if(document.at("format")==wire::RendererIR{}.format||document.at("format")==wire::RenderSession{}.format){
        ensure(!(o.headless&&request.explicitWindow),"--window conflicts with --headless");
        if(auto hz=request.overrides.clock.displayHz)o.fps=*hz;
        if(auto start=request.overrides.clock.startSeconds)o.seek=*start;
        ensure(request.sceneOption.empty(),"Renderer programs cannot use scene option "+request.sceneOption);
        return studio::host::checkRenderer(o,render::Session::prepare(std::move(input)),host.rendererSources,host.solver);
    }
    ensure(!host.rendererSources&&o.bindings.empty(),"Renderer inputs require a Renderer program");
    ensure(o.budgetUs==UINT32_MAX,"--budget-us requires a Renderer program");
    ensure(input.size()<=Program::maxSourceBytes,"Program missing or too large: "+pathText(o.ir));
    if(document.at("format")==wire::ComputeDocument{}.format){
        ensure(!o.eventSources,"Pipeline events require a Renderer or scene program");
        ensure(o.headless&&!o.xr,"Compute programs require --headless without XR");
        ensure(request.sceneOption.empty()&&request.renderOption.empty(),
               "Compute programs cannot use scene option "+request.sceneOption+request.renderOption);
        ensure(!o.warmup||!o.metrics.empty(),"Compute --warmup requires --metrics");
        return document.get<wire::ComputeDocument>().compute;
    }
    ensure(o.readback.empty(),"No compute readbacks in this program");
    auto program=Program::read(std::move(input));
    cost.typed=Clock::now();
    const auto active=startup::resolve(program.runtime(),request.overrides);
    static_cast<contract::ClockValues&>(o)=active.clock;
    o.simulation=active.simulation;
    if(o.endSeconds>0){
        ensure(o.headless&&!o.xr&&!o.watch&&!o.paused&&!o.loop&&!o.realtimeClock()&&!o.samplesLiveInput(),
               "An exclusive endpoint requires uninterrupted indexed playback");
        const auto required=displayCount(o.seek,o.endSeconds,o.fps);
        ensure(!request.frameLimit||required==o.frames,"Frame count conflicts with exclusive endSeconds");
        o.frames=required;
    }
    checkSceneEvents(o,program.outputs());
    if(o.simulation==wire::SimulationMode::Realtime){
        ensure(!o.pipelineSimulation,"Realtime simulation conflicts with deterministic --pipeline-simulation");
        ensure(!o.exact,"Realtime simulation conflicts with --exact recording");
    }
    if(o.commands()){
        ensure(!o.realtimeClock(),"Command tapes require an indexed fixed clock");
        ensure(!program.sequenceInput()||!program.sequenceInput()->inputTake,
               "Choose command tape or input take");
    }
    if(o.profile&&!o.metrics.empty()&&o.realtimeClock())o.checkDiagnosticPaths(o.stepMetrics());
    if(report||program.runtime())active.describe(std::cout);
    return program;
}
// Wall clock boundaries. Capture the first handoff using the timestamps
// already available on the player thread. Serialize only after leaving it.
struct StartupCost {
    using Time=Clock::time_point;
    Time entry,run=Clock::now(),admitted,opened,device,outputs,world,loop,first,submit,handoff;
    AdmissionCost program{};
    void report(const Device& gpu,const Options& options)const{
        if(handoff==Time{})return;
        const auto start=entry==Time{}?run:entry;
        const nlohmann::json timing={
            {"host_ms",millis(start,run)},{"admission_ms",millis(run,admitted)},
            {"program",{{"bytes",program.bytes},{"read_ms",millis(program.begin,program.read)},
                        {"json_ms",millis(program.read,program.parsed)},
                        {"typed_ms",millis(program.parsed,program.typed)}}},
            {"platform_ms",millis(admitted,opened)},{"device_ms",millis(opened,device)},
            {"renderer_ms",millis(device,outputs)},{"world_ms",millis(outputs,world)},
            {"services_ms",millis(world,loop)},{"until_frame_ms",millis(loop,first)},
            {"frame_prepare_ms",millis(first,submit)},{"frame_submit_ms",millis(submit,handoff)},
            {"to_handoff_ms",millis(start,handoff)},{"api",gpu.api},{"adapter",gpu.props.deviceName},
            {"driver",gpu.props.driverVersion},{"graphics_family",gpu.family},
            {"multiview_limit",gpu.maxMultiviewViewCount},{"render_extent",{options.extent.width,options.extent.height}}
        };
        std::cout<<"host_startup "<<timing.dump()<<'\n';
    }
};
static int play(Device& gpu,host::Displays& screens,XrHost* xr,Options& o,StartupCost& boot,
                Document admitted,ProgramReload::Stamp initialStamp,PlayerHost host,control::Tape* tape){
    if(auto* package=std::get_if<host::RenderProgram>(&admitted))
        return studio::host::runRenderer(gpu,o,*package,screens,xr,host.surfaces&&host.surfaces->projectionTarget?
            *host.surfaces->projectionTarget:std::string_view{});
    if(auto* compute=std::get_if<wire::ComputePlan>(&admitted))
        return runCompute(gpu,o,std::move(*compute));
    auto loaded=std::get<Program>(std::move(admitted));

    Jobs jobs(o.workers);
    Metrics metrics(o);
    HostInterval hostInterval;
    Probes probes(o.probes);
    ActorLog actors(o.actorLog);
    ViewLog views(o.viewLog);
    PalmAudit palmAudit(o.palmAudit);
    LimbAudit limbAudit(o.limbAudit);
    MeshAudit meshAudit(o.meshAudit,o.solidAudit,o.stageAudit);
    FingerAudit fingers(o.fingerAudit,o.digitAudit);
    ControllerFeed controllers;
    InputLog inputLog(o.inputLog);
    FeedbackStats haptics;
    EventLog eventLog(o.events);
    std::vector<std::unique_ptr<Capture>> captures;
    SceneRenderer renderer(gpu,o.extent,o.shadow,o.spv);
    screens.attach(renderer,xr,host.surfaces&&host.surfaces->projectionTarget?
                   std::string_view(*host.surfaces->projectionTarget):std::string_view{});
    renderer.setTimingSink([&](const RenderTiming& t){metrics.retire(t);});
    Preview preview(screens.events(),o);
    boot.outputs=Clock::now();
    Session session(gpu,renderer,o,jobs,host.solver?*host.solver:PhysicsProvider{},std::move(loaded),host.modules);
    boot.world=Clock::now();
    metrics.describe(session.presentationTasks->schema(),session.submitTasks->graph.schema());
    session.recording=inputLog.active()?&inputLog:nullptr;
    const auto init=session.physicsStats();
    if(init.prewarmSteps)std::cout<<"warmup_physics_steps="<<init.prewarmSteps<<" load_ms="<<init.prewarmMs
        <<" load_targets="<<init.prewarmLoads<<" joint_targets="<<init.prewarmReports
        <<" request_ms="<<init.prewarmRequestMs<<"\n";
    if(!o.sceneDump.empty())session.program.save(o.sceneDump);
    OutputClock camera(o,session.sequence,renderer.captureStreams());
    auto bindControls=[&]{
        preview.captureEnabled=camera.manual();
        if(!preview.captureEnabled)preview.shot=preview.recording=false;
    };
    bindControls();
    const bool scheduled=camera.scheduled,integrate=camera.integrate;
    auto validateDepth=[&]{
        for(uint32_t i=0;i<camera.count();++i)
            ensure(!renderer.captureShape(o.depth,i).depth||session.eval.scene.output.exr,
                   "--depth requires output.exr in a captured program");
    };
    if(scheduled)validateDepth();
    if(scheduled&&!o.exact&&!session.sequence.shutter.taps.empty())
        std::cout<<"shutter=instantaneous (use offline --exact to integrate multiple samples)\n";
    auto openCamera=[&]{
        if(!captures.empty())return;
        validateDepth();
        std::vector<Capture*> writers;
        const bool multiple=camera.count()>1;
        const bool periodic=o.photoEvery||camera.periodic();
        CaptureConfig defaults;
        if(!o.photos.empty()&&periodic&&!integrate)renderer.prepareCapture(o.depth);
        renderer.snapshotBudget(defaults.queueDepth*uint32_t(camera.count()),defaults.maxQueuedBytes);
        for(uint32_t i=0;i<camera.count();++i){
            CaptureConfig cfg;
            const auto shape=renderer.captureShape(o.depth,i);
            ensure(uint64_t(shape.width)*shape.height*shape.layers*(shape.depth?12:8)<=cfg.maxQueuedBytes,
                   "Camera readback exceeds capture snapshot budget");
            // Never use untrusted target names as path components. Names and
            // dense identities appear together in the take log.
            const auto stem="output-"+std::to_string(i);
            if(!o.photos.empty())cfg.directory=o.photos;
            if(multiple)cfg.directory/=stem;
            if(integrate)cfg.warmup={shape.width,shape.height,shape.layers,shape.depth,periodic?2u:1u};
            cfg.bytesPerSecond=o.slowDisk;
            if(o.profile&&!o.metrics.empty()){
                cfg.deliveryTrace=o.deliveryMetrics();
                if(multiple)cfg.deliveryTrace+=("."+stem+".csv");
            }
            cfg.mode=o.exact?CaptureMode::Exact:CaptureMode::Realtime;
            auto& c=captures.emplace_back(std::make_unique<Capture>(cfg));
            writers.push_back(c.get());
            if(multiple)std::cout<<"output="<<i<<" target="<<std::quoted(renderer.captureName(i))<<" ";
            std::cout<<"take="<<std::quoted(pathText(c->directory()))<<std::endl;
        }
        renderer.setCaptures(writers,o.realtimeClock()&&!o.exact);
    };
    if(integrate)renderer.prepareExposure(o.spv,o.depth);
    if(!o.photos.empty())openCamera();
    if(o.profile){
        reportMemory(gpu,"loaded");
        if(session.solver)for(bool standby:{false,true}){
            if(auto s=session.solver->storage(standby))
                std::cout<<"physics_memory scene="<<(standby?"standby":"active")
                         <<" sdk_local="<<s->sdkDevice<<" sdk_mapped="<<s->sdkMapped
                         <<" publish_local="<<s->publishDevice<<" publish_mapped="<<s->publishMapped
                         <<" snapshot_local="<<s->snapshotDevice
                         <<" total_local="<<(s->sdkDevice+s->publishDevice+s->snapshotDevice)<<"\n";
        }
    }
    std::optional<ProgramReload> reload;
    std::optional<ProgramReload::Prepared> preparing;
    auto pollCandidate=[&]() -> std::optional<ProgramReload::Prepared>{
        // Hold a single CPU candidate while the new topology is allocated.
        // Later saves coalesce in the reader until this reservation retires.
        renderer.releaseCast(jobs); // retry a ready or backpressured retirement
        if(!preparing)preparing=reload->poll();
        if(!preparing)return {};
        auto& next=*preparing;
        try{
            if(next.candidate&&!renderer.reserveCast(next.candidate->cast.members,jobs,next.revision))return {};
        }catch(...){
            renderer.releaseCast(jobs);
            const bool current=next.revision==reload->revision();
            reload->retire(next);
            preparing.reset();
            if(current)throw;
            return {};
        }
        if(next.revision!=reload->revision()){
            renderer.releaseCast(jobs);
            reload->retire(next);
            preparing.reset();
            return {};
        }
        return std::exchange(preparing,std::nullopt);
    };
    auto beginReload=[&](bool monitor){
        std::optional<entities::ImportContext> imports;
        if(!o.foregroundAssets)imports=session.imports();
        ProgramReload::Probe probe;
        if(auto inputs=renderer.prepareInputs()){
            probe=[ready=std::move(inputs)](const Program& candidate){
                const auto* plan=candidate.compute();
                return !plan||ready(*plan);
            };
        }
        reload.emplace(o.ir,initialStamp,monitor,jobs,ProgramReload::defaultPeriod,std::move(imports),std::move(probe));
        if(o.foregroundAssets&&monitor)reload->published(session.assets);
    };
    if(o.watch)beginReload(true);
    uint64_t refSpace=0;
    const auto calibration=o.profile&&!o.metrics.empty()&&session.streaming()?gpu.sampleClock():Calibration{};
    const auto started=Clock::now();
    std::cout<<"start extent="<<o.extent.width<<"x"<<o.extent.height<<"x2 shadow="<<o.shadow<<" rate="<<o.rate
             <<" vertices="<<renderer.vertexCount()<<" physics="<<(!session.solver?"inactive":o.cpu?"cpu":"direct")<<" frames="<<o.frames<<std::endl;
    PlaybackClock playback(PlaybackPlan::resolve(o),camera.plan(),session.sequence,started);
    std::cout<<"simulation_clock="<<(session.streaming()?"realtime":"fixed")
             <<" display_clock="<<playback.source()<<'\n';
    ensure(!o.photoWarmup||camera.periodic(),"--photo-warmup requires --photo-hz or an authored periodic exposure");
    std::optional<control::Endpoint> ipc;
    if(!o.ipc.empty()||tape)ipc.emplace(o,session.streaming(),session.extensions.get(),tape);
    Inputs held;
    uint64_t cycles{},retiredEvents{},retiredSteps{},unfinishedSteps{},terminalShots{},cancelledSteps{};
    auto emit=[&](EventLog::Delivery delivery,double seconds){
        auto& view=session.shown;
        if(session.extensions)session.extensions->publish(view,
            {delivery.frame.value_or(UINT64_MAX),seconds,delivery.presented,delivery.retiring});
        if(!delivery.retiring)haptics.dispatch([&](const Pulse& pulse){
            return xr?xr->pulse(pulse.side,pulse.amplitude,pulse.seconds,pulse.hz):HapticResult::Unavailable;
        },session.sequence,view.events,session.epoch==1?o.seek:0);
        eventLog.consume(view.events,session.sequence,bool(view.properties),view.tick,delivery);
    };
    boot.loop=Clock::now();
    while(playback.more()){
        const auto i=playback.frame(),displays=playback.display();
        if(auto wait=playback.waitNs(Clock::now()))SDL_DelayPrecise(wait);
        if(i==o.warmup&&metrics.recording())hostInterval.begin(i);
        const auto start=Clock::now();
        preview.poll(session.epoch);
        if(preview.retiring)preview.retiring=screens.retire(renderer);
        if(ipc)ipc->poll(preview,session.epoch,preview.suspended()||
                         (xr&&!xr->running()),reload?reload->revision():0,renderer,captures,camera.requests,
                         session.sequence.controls.take.has_value(),reload?reload->waitingInputs():0);
        auto inputRead=Clock::now();
        if(preview.exit||(xr&&xr->closing()))break;
        if(std::exchange(preview.reload,false)){
            if(!reload)beginReload(false);
            reload->request();
        }
        if(reload){
            try{
                if(auto next=pollCandidate()){
                    const auto commit=Clock::now();
                    Session::Edit edit;
                    try{
                        checkSceneEvents(o,next->program.outputs());
                        edit=session.edit(next->program,next->candidate.get());
                        if(!edit.applied()){
                            next->program=session.install(o.ir,std::move(next->program),std::move(next->sequence),commit,
                                                          std::move(next->candidate));
                            preview.reset=false;playback.restart(start);camera.seek(0);
                        }
                    }catch(...){
                        renderer.releaseCast(jobs);
                        reload->retire(*next);
                        throw;
                    }
                    renderer.releaseCast(jobs);
                    reload->retire(*next,session.assets);
                    camera.rebind(renderer.captureStreams());
                    bindControls();
                    preview.windowBlocked=false;
                    std::cout<<"reload="<<next->revision<<" epoch="<<session.epoch<<" frame="<<i<<" bytes="<<next->bytes
                             <<" read_ms="<<millis(next->begin,next->read)<<" queue_ms="<<millis(next->read,next->parse)
                             <<" decode_ms="<<millis(next->parse,next->decoded)
                             <<" stage_ms="<<millis(next->decoded,next->finish)
                             <<" dispatch_ms="<<millis(next->finish,commit)<<" commit_ms="<<millis(commit)
                             <<" constants="<<edit.constants<<" outputs="<<edit.outputs<<" decode_worker="<<next->onPool<<" backpressure="<<reload->backpressure()
                             <<" sampling="<<edit.sampling<<" compute="<<edit.compute<<" reused="<<edit.reused
                             <<" reused_document="<<next->reusedDocument<<std::endl;
                    if(ipc)ipc->reloaded(next->revision);
                    preview.message("Program reloaded");
                }
            }catch(const std::exception& e){
                if(ipc)ipc->rejected(reload->revision());
                preview.message(std::string("Kept previous program. ")+e.what());
            }
        }
        if(std::exchange(preview.reset,false)){session.reset();playback.restart(start);camera.seek(0);}
        StereoView eyes;
        XrFrame xrFrame{xr};
        if(xr){
            xrFrame.active=xr->begin(eyes);
            controllers.observe(xr->controller(ControllerSide::Left),xr->controller(ControllerSide::Right));
            inputRead=Clock::now();
            inputLog.observation(controllers,session.epoch,xrFrame.active);
            if(!xrFrame.active){
                session.suspend();
                if(!xr->running()&&!xr->closing())std::this_thread::sleep_for(std::chrono::milliseconds(5));
                playback.suspend(Clock::now());continue;
            }
            if(refSpace!=xr->trackingRevision()){refSpace=xr->trackingRevision();session.historyCut=true;}
        }
        uint32_t slot=uint32_t(i%Frames);
        if(!preview.begin(renderer,slot)){
            session.suspend();
            if(!xr||preview.windowBlocked)SDL_Delay(10);
            playback.suspend(Clock::now());continue;
        }
        Measure m=session.pipeline.begin(i,metrics.begin(slot));m.wait=millis(start);
        auto sample=playback.admit(start,o.paused,session.sequence.duration,
                                    {xr?xr->predictedTimeNs():0,xr?xr->predictedPeriodNs():0});
        std::optional<PreparedSnapshot> terminal;
        if(sample.wrapped){
            const auto cut=Clock::now();
            if(sample.finishCycle){
                ++cycles;
                terminal=session.finishCycle(held,m);
                retiredEvents+=session.shown.events.count;
                retiredSteps+=m.simSteps;
                unfinishedSteps+=terminal->time.tick-session.shown.tick;
                cancelledSteps+=session.fixedWorld->completedTick()-session.shown.tick;
                const bool requested=preview.captureEnabled&&session.shown.feedback.capture;
                if(requested){
                    playback.split(sample);
                    ++terminalShots;
                }else{
                    emit({.retiring=true},session.sequence.duration);
                    terminal.reset();
                    const auto wait=m.wait;
                    m=session.pipeline.begin(i,metrics.begin(slot));
                    m.wait=wait;
                }
            }
            if(sample.wrapped){
                session.reset();camera.seek(0);
                m.loopResetMs=millis(cut);
            }
        }
        sample.stamp(m);
        const auto t=sample.time.at;
        Inputs inputs;
        auto& input=inputs.desktop;
        if(terminal&&!sample.present)inputs=held;
        else{
            preview.sample(inputs,session.epoch);
            input.timestamp=t;
            if(xr)controllers.sample(inputs,t);
            if(ipc)ipc->sample(inputs,session.epoch);
        }
        if(ipc)ipc->begin(session.epoch,session.shown.tick,t);
        auto draw=session.frame(sample.time,inputs,m,float(o.extent.width)/float(o.extent.height),
                                xr?&eyes:nullptr,terminal?&*terminal:nullptr);
        if(!terminal&&((o.loop&&o.samplesLiveInput())||o.endSeconds>0)){
            held=inputs;
            held.controllerRelease=held.desktopRelease=held.controller.cancelled=false;
        }
        if(sample.present){
            probes.sample(session,m);actors.sample(session,m);palmAudit.sample(session,m);limbAudit.sample(session,m);meshAudit.sample(session,m,draw);
            fingers.sample(session,m,draw);
        }
        emit({i,terminal.has_value(),sample.present},t);
        if(ipc)ipc->complete(i,session.shown.tick);
        auto submit=Clock::now();
        const bool final=sample.final;
        bool ignored=false;
        auto r=camera.sample(m,session.eval.scene.output,final,sample.capture,
                             {terminal&&!sample.present?ignored:preview.shot,session.shown.feedback.capture,preview.recording},sample.outputs);
        if(o.exact&&r.photo)renderer.finishCapture();
        if(r.photo||integrate){
            validateDepth(); // The program may have changed since the previous sample.
            if(r.photo||sample.capture)openCamera();
        }
        if(integrate){
            CaptureFrame metadata{};
            metadata.id=i;metadata.version=m.version;metadata.timeSeconds=t;
            metadata.timing=r.timing;metadata.outputs=r.options;
            r.exposure=playback.exposure(metadata);
            for(auto& op:r.exposure){
                m.exposureTaps+=op.weight>0;
                m.exposureWrites+=bool(op.complete);
            }
        }
        m.photo=r.photo||(integrate&&sample.capture);
        if(sample.present&&!o.framesDir.empty()&&displays%o.sampleEvery==0){
            r.still=true;r.sequenceFile=leftRight(o.framesDir,displays);
        }
        if(!o.still.empty()&&final){r.still=true;r.stillFile=o.still;}
        if(!o.desktopShot.empty()&&final){r.desktop=true;r.desktopFile=o.desktopShot;}
        if(!xr&&inputLog.active())
            inputLog.selected({session.epoch,i,displays,m.tick,t,sample.present},
                              session.leftInput,session.rightInput,nullptr);
        const auto next=playback.forecast();
        session.submit(m,next,inputs,{slot,draw,preview.viewport(),r});
        const auto drawReturn=xr&&inputLog.active()?Clock::now():Clock::time_point{};
        if(auto event=std::exchange(preview.handEventNs,0);event&&m.owner==uint32_t(Owner::Desktop)){
            auto until=SDL_GetTicksNS();if(until>=event)m.inputEventMs=double(until-event)*1.e-6;
        }
        xrFrame.finish(true);
        const auto frameEnd=Clock::now();
        if(!i){boot.first=start;boot.submit=submit;boot.handoff=frameEnd;}
        m.record=millis(submit,frameEnd);
        if(m.owner==uint32_t(Owner::Desktop)||m.owner==uint32_t(Owner::Controller))m.inputAgeMs=millis(inputRead,frameEnd);
        views.sample(draw,m,o.extent,session.headsetActive,session.sampleCamera.convergence);
        if(xr&&inputLog.active()){
            const InputLog::XrStamp stamp{controllers.data(true).sequence,controllers.data(false).sequence,
                                         sample.predictedNs,inputRead,drawReturn,frameEnd,xr->predictedPeriodNs()};
            inputLog.selected({session.epoch,i,displays,m.tick,t,sample.present},
                              session.leftInput,session.rightInput,&stamp);
        }
        m.ms=millis(start);
        metrics.started[slot]=start;
        metrics.cpu[slot]=m;
        if(ipc&&(!terminal||sample.present))ipc->published(session.epoch,m,session.shown,inputs,session.leftInput,session.rightInput);
        playback.submitted();
    }
    const auto i=playback.frame(),displays=playback.display();
    hostInterval.end(i);
    if(o.profile||!host.arguments.empty())boot.report(gpu,o);
    ensure(!session.pipeline.ready(),"Unconsumed simulation batch at end of playback");
    session.stopRealtime();
    renderer.flush();
    if(!captures.empty())renderer.finishCapture();
    if(o.endSeconds>0&&!playback.more()){
        // The last acquired sample has retired. Close the transport once,
        // without another display, camera request, native input or forecast.
        Measure end;end.frame=i;
        const auto start=Clock::now();
        const auto closing=session.advanceTo(held,end,o.endSeconds,true);
        emit({.retiring=true},o.endSeconds);
        std::cout<<"interval_end tick="<<closing.time.tick<<" completed="<<session.shown.tick
                 <<" tail_steps="<<end.simSteps<<" elapsed_ms="<<millis(start)<<'\n';
    }
    session.finishLoop();
    if(session.extensions)session.extensions->finish(&std::cout);
    views.finish();
    std::printf("rendered=%llu presented=%llu wall_ms=%.3f dropped_events=%llu\n",(unsigned long long)i,
                (unsigned long long)displays,millis(started),(unsigned long long)session.shown.events.missed);
    if(cycles)std::cout<<"cycles="<<cycles<<" retired_events="<<retiredEvents<<" retired_steps="<<retiredSteps
                       <<" unfinished_steps="<<unfinishedSteps<<" cancelled_steps="<<cancelledSteps
                       <<" terminal_captures="<<terminalShots<<'\n';
    if(haptics.requested)std::cout<<"feedback requested="<<haptics.requested<<" submitted="<<haptics.submitted
        <<" limited="<<haptics.limited<<" failed="<<haptics.failed<<"\n";
    if(integrate)std::cout<<"shutter_photos="<<playback.issued()<<" shutter_peak_slots="<<playback.peakSlots()<<"\n";
    metrics.report();
    if(session.stepTrace){
        RealtimeTrace::writeCalibration(o.calibrationMetrics(),calibration,gpu.sampleClock());
        session.stepTrace->write(o.stepMetrics());
        session.stepTrace->writeDevice(o.deviceMetrics());
        std::cout<<"realtime_trace steps="<<session.stepTrace->count()
                 <<" overflow="<<session.stepTrace->dropped()<<'\n';
    }
    hostInterval.report(std::cout);
    if(o.profile)reportMemory(gpu,"retired");
    int errors=(eventLog.active()&&session.shown.events.missed)?1:0;
    if(!captures.empty()){
        for(auto& writer:captures)writer->finish();
        std::cout<<"camera_clock requests="<<camera.requests<<" periodic="<<camera.periodicRequests
                 <<" key_presses="<<camera.keyPresses<<" actions="<<camera.actions
                 <<" skipped="<<camera.skipped<<" max_delay_ms="<<camera.maxDelaySeconds*1e3<<"\n";
        if(auto stats=renderer.snapshotBudget();stats.live||stats.reserved||
           (o.exact&&(stats.rejected||stats.undelivered)))++errors;
        if(auto f=renderer.snapshotBudget();f.captured||f.rejected)
            std::cout<<"frozen_camera captured="<<f.captured<<" drawn="<<f.drawn<<" rejected="<<f.rejected
                     <<" cancelled="<<f.cancelled<<" pending="<<f.live<<" held_bytes="<<f.reserved
                     <<" peak_bytes="<<f.peak<<" max_lag_frames="<<f.maxLag<<" stages="<<f.stages
                     <<" submissions="<<f.submissions<<" paused="<<f.paused<<" measured="<<f.measured
                     <<" gpu_us="<<f.gpuUs<<" max_batch_us="<<f.maxBatchUs<<" over_budget="<<f.overBudget
                     <<" tail_submissions="<<f.tailSubmissions<<" tail_gpu_us="<<f.tailGpuUs
                     <<" tail_draws="<<f.tailDraws<<" tail_read_bytes="<<f.tailReadbackBytes
                     <<" undelivered="<<f.undelivered<<" joined="<<f.joined<<" deliveries="<<f.deliveries<<"\n";
        if(auto q=renderer.outputStats();q.polls)
            std::cout<<"camera_retire polls="<<q.polls<<" not_ready="<<q.notReady
                     <<" early_frames="<<q.earlyFrames<<"\n";
        for(uint32_t stream=0;stream<captures.size();++stream){
            if(captures.size()>1)
                std::cout<<"output="<<stream<<" target="<<std::quoted(renderer.captureName(stream))
                         <<" requests="<<camera.requested(stream)<<" skipped="<<camera.missed(stream)<<"\n";
            auto s=captures[stream]->stats();
            if(auto q=renderer.outputStats(stream);q.submitted||q.rejected)
                std::cout<<"encoder_submitted="<<q.submitted<<" accepted="<<q.accepted<<" rejected="<<q.rejected
                         <<" cancelled="<<q.cancelled<<" pending="<<q.pending<<" peak_pending="<<q.peakPending
                         <<" held_bytes="<<q.heldBytes<<" peak_held_bytes="<<q.peakHeldBytes
                         <<" max_lag_frames="<<q.maxLagFrames<<" retries="<<q.delayedRetries
                         <<" max_sample_lag_frames="<<q.maxSampleLagFrames<<"\n";
            std::cout<<"photos submitted="<<s.submitted<<" written="<<s.written<<" dropped="<<s.dropped
                     <<" failed="<<s.failed<<" invalid="<<s.invalid<<" nonfinite="<<s.nonFiniteSamples
                     <<" peak_bytes="<<s.peakPendingBytes<<" skipped="<<camera.missed(stream)
                     <<" snapshot_peak_bytes="<<s.peakSnapshotBytes<<" reused="<<s.reusedSnapshots
                     <<" handoffs="<<s.readbackHandoffs<<" handoff_bytes="<<s.readbackBytes
                     <<" skipped_readbacks="<<s.skippedReadbacks<<" "<<s.lastError<<"\n";
            if(s.invalid||s.failed||s.manifestErrors||s.nonFiniteSamples||(o.exact&&s.submitted!=s.written))++errors;
        }
    }
    auto p=session.physicsStats();
    std::cout<<"physics steps="<<session.shown.totals.steps<<" grabs="<<session.shown.totals.grabs<<" releases="<<session.shown.totals.drops<<" touches="<<session.shown.totals.enter
             <<" missing="<<session.shown.totals.invalid<<" peak_height="<<session.shown.totals.peakHeight<<" min_hand_y="<<session.shown.totals.minY
             <<" errors="<<p.errors<<" warnings="<<p.warnings<<" sdk_submits="<<p.sdkSubmissions
             <<" timed="<<p.timedSdkSubmissions<<" sdk_ms="<<p.sdkGpuNanoseconds*1.e-6
             <<" sdk_wait_ms="<<p.sdkWaitNanoseconds*1.e-6<<" sdk_peak_bytes="<<p.sdkPeakDeviceBytes<<"\n";
    if(o.profile)std::cout<<"joint_batches="<<p.jointBatches<<" joint_reports="<<p.jointReports<<" joint_bytes="<<p.jointBytes<<"\n";
    if(o.profile)std::cout<<"solver_input_batches="<<p.inputBatches<<" solver_input_rows="<<p.inputRows
                          <<" solver_input_bytes="<<p.inputBytes<<"\n";
    if(p.errors||session.shown.totals.invalid)++errors;
    if(tape&&!errors&&!gpu.validationErrors)tape->finish();
    return errors;
}
static Document prepare(Options& o,int argc,char** argv,PlayerHost host,AdmissionCost& cost,
                        ProgramReload::Stamp* stamp=nullptr){
    o.eventSources=host.events;
    auto request=o.parse(argc,argv,host.arguments,host.surfaces);
    if(stamp&&o.watch)*stamp=ProgramReload::stamp(o.ir);
    auto document=admit(o,request,!host.arguments.empty(),host,cost);
    ensure(host.modules.empty()||std::holds_alternative<Program>(document),"Native world tasks require a scene");
    if(host.solver||!stamp){
        const auto* program=std::get_if<Program>(&document);
        const auto* renderer=std::get_if<host::RenderProgram>(&document);
        const bool physics=renderer&&renderer->sources&&renderer->sources->usesPhysics;
        const bool disabled=host.solver&&!host.solver->allowed();
        ensure(!host.solver||program||physics||disabled,"A solver provider requires a scene or a bound physics input");
        // --check must also verify an implicit registration on demand. Ordinary
        // playback opens the provider once, when it creates the live solver.
        auto probe=[&]{
            if(host.solver)host.solver->check();
            else PhysicsProvider{}.check();
        };
        if(physics&&(!stamp||disabled))probe();
        if(program&&(!stamp||disabled)){
            Evaluation initial;
            program->init(initial);
            if(initial.scene.world->simulate()||o.pad||o.fluid){
                try{probe();}
                catch(const std::exception& error){
                    throw std::invalid_argument("Required world.physics port studio_solver_v1 in "+pathText(o.ir)+": "+error.what());
                }
            }
        }
    }
    if(auto* renderer=std::get_if<host::RenderProgram>(&document)){
        studio::host::checkTargets(o,renderer->package,host.surfaces);
    }else if(host.surfaces){
        const auto* program=std::get_if<Program>(&document);
        studio::host::validateSurfaces(*host.surfaces,program?program->outputs():nullptr);
    }
    return document;
}
void checkLaunch(int argc,char** argv,PlayerHost host){
    Options o;
    AdmissionCost cost{};
    prepare(o,argc,argv,host,cost);
    std::optional<control::Tape> tape;
    if(o.commands())tape.emplace(o,host.modules,host.commandReplaySha256);
    if(host.modules.empty()){
        if(tape)tape->bind(nullptr);
        return;
    }
    // Query each selected module once, even for checks from embedded hosts.
    // Describing a tape never activates the systems or starts a game world.
    devices::Extensions modules(host.modules);
    if(tape){
        control::Tape::validate(modules.catalog());
        control::Bus descriptions(modules);
        tape->bind(&descriptions);
    }
    modules.finish();
}
int run(int argc,char** argv,PlayerHost host){
    StartupCost boot{host.entry};
    Options o;
    ProgramReload::Stamp initialStamp{};
    auto document=prepare(o,argc,argv,host,boot.program,&initialStamp);
    // Admit a journal once, before starting a device or opening any output.
    std::optional<control::Tape> tape;
    if(o.commands())tape.emplace(o,host.modules,host.commandReplaySha256);
    boot.admitted=Clock::now();
    std::vector<wire::HostWindow> defaults;
    if(!host.surfaces&&!o.headless)
        defaults.push_back({{},o.window.width,o.window.height,"Stereo Studio",false,!o.novsync});
    const auto& windows=host.surfaces?host.surfaces->windows:defaults;
    studio::host::Desktop desktop;
    desktop.open(windows,host.visible);
    Device gpu;
    std::unique_ptr<XrHost> xr;
    if(o.xr){xr=std::make_unique<XrHost>();xr->init();}
    // Decide once, after authoring presets and explicit overrides have merged.
    // A live external producer can block the queue that owns its submission.
    const bool liveProducer=o.realtimeClock()&&!o.cpu&&std::holds_alternative<Program>(document);
    int errors;
    {
        studio::host::Displays screens(desktop,gpu,windows,host.surfaces||o.profile);
        auto platform=screens.bootstrap(xr.get());
        boot.opened=Clock::now();
        const auto* renderer=std::get_if<host::RenderProgram>(&document);
        const auto* package=renderer?&renderer->package:nullptr;
        const auto rays=package?package->rayRequirements():render::RayRequirements{};
        platform.rayTracing=rays.trace;
        platform.sampledImageIndexing=package&&package->requiresSampledImageIndexing();
        if(package){
            platform.images=package->imageFeatures();
            platform.mesh=package->meshRequirements();
            platform.arithmetic=package->arithmeticFeatures();
        }
        gpu.init(platform,o.validate,o.gpu,o.api,rays.query,host.allowPeer&&liveProducer);
        if(liveProducer)std::cout<<"producer_queue="<<(gpu.producerQueue()==gpu.queue?"shared":"same_family")<<'\n';
        if(xr){xr->attach(gpu);if(!o.extent.width)o.extent=xr->extent();}
        boot.device=Clock::now();
        errors=play(gpu,screens,xr.get(),o,boot,std::move(document),initialStamp,host,tape?&*tape:nullptr);
        screens.summarize();
    }
    if(xr)xr->detach();
    gpu.destroy();
    std::cout<<"Vulkan errors="<<gpu.validationErrors<<" warnings="<<gpu.validationWarnings<<" loader="<<gpu.loaderMessages<<std::endl;
    return errors||gpu.validationErrors?2:0;
}
} // namespace studio
