#pragma once
#include "Launch.hpp"
#include "control/Tape.hpp"
#include "Contact.hpp"
#include "World.hpp"
#include "DynamicsLog.hpp"
#include "Jobs.hpp"
#include "Submission.hpp"
#include "SimulationPipeline.hpp"
#include "SimulationInput.hpp"
#include "FixedWorld.hpp"
#include "Interaction.hpp"
#include "RealtimeWorld.hpp"
#include "entities/Candidate.hpp"
#include "ShaderBundle.hpp"
#include "FilterPlan.hpp"
#include "bridge/scene/SceneRenderer.hpp"
#include "bridge/PhysicsDevice.hpp"
#include "bridge/SceneSources.hpp"
#include "character/Animation.hpp"
#include <glm/gtc/quaternion.hpp>
#include <cstdio>
#include <memory>
namespace studio {
struct Session {
    Device& gpu;SceneRenderer& renderer;Options& options;
    Jobs& jobs;
    std::unique_ptr<PresentationTasks> presentationTasks;
    std::unique_ptr<submission::Tasks<submission::Frame>> submitTasks;
    std::unique_ptr<FixedWorld> fixedWorld;
    FixedPublication shown;
    SimulationPipeline pipeline;
    InputHistory history;
    bridge::SceneSources::History demand;
    Program program;
    Character actor;
    Cast cast;
    std::unique_ptr<entities::Scene> objects;
    std::unique_ptr<devices::Extensions> extensions;
    Camera sampleCamera;
    float focusDistance{};
    bool headsetActive{};
    Animation graph;
    ContactHand contact;
    std::unique_ptr<PressureProbe> pressure;
    PressureResult compression;
    bool pressureAuthored{};
    glm::vec3 surfacePoint(const Character& c,uint32_t vertex)const{
        if(&c==&actor&&compression.packet.active())return pressure->point(c,vertex,compression.packet);
        return c.surfacePoint(vertex);
    }
    Evaluation eval;
    Sequence sequence;
    HandIntent leftInput,rightInput;
    InputLog* recording{};
    PhysicsConfig cfg;
    // Consumers may inspect the live solver only in the protected CPU phase.
    // A submitted frame owns its own PhysicsRead, independent of this pointer.
    PhysicsProvider physicsSdk;
    const Physics* solver{};
    std::unique_ptr<SimulationStream> stream;
    PhysicsState state;
    DynamicsLog log;
    std::unique_ptr<RealtimeTrace> stepTrace;
    std::unique_ptr<RealtimeWorld> realtime;
    bool streaming()const noexcept{
        return options.realtimeClock();
    }
    void stopRealtime(){
        if(!realtime)return;
        auto retire=std::move(realtime);
        retire->stop(recording);
    }
    void suspend(){
        if(realtime)realtime->suspend();
    }
    PhysicsMetrics physicsStats()const{
        ensure(!realtime||!realtime->active(),"Live solver metrics require a stopped producer");
        return solver?solver->metrics():PhysicsMetrics{};
    }
    std::unique_ptr<SimulationStream> preparePhysics(const PhysicsConfig& settings,bool pair) {
        const auto device=bridge::physicsDevice(gpu);
        // One display lease may outlive all in-flight frame slots while
        // the independent writer publishes newer samples.
        const uint32_t held=Frames+uint32_t(streaming());
        const auto readers=pair?PhysicsStreamLimits{.singleReaders=0,.pairReaders=held}:
            PhysicsStreamLimits{.singleReaders=held};
        auto next=std::make_unique<SimulationStream>(physicsSdk.acquire(device),device,settings,readers);
        if(options.prepareLoop)next->prepareLoop();
        return next;
    }
    void activatePhysics(std::unique_ptr<SimulationStream> next) noexcept {
        pipeline.discard();
        stream=std::move(next);
        solver=stream?&stream->solver():nullptr;
    }
    void finishLoop(){
        stopRealtime();
        if(stream)stream->finishLoop();
    }
    uint64_t epoch{},activeWorld{};
    bool historyCut=true,deviceOutput=false;
    double loadMs{};
    std::shared_ptr<const entities::ImportContext::Catalog> assets;
    fs::path shaderDirectory;

    Session(Device& d,SceneRenderer& r,Options& o,Jobs& tasks,PhysicsProvider provider={},
            std::optional<Program> loaded={},std::span<const fs::path> modules={}):
        gpu(d),renderer(r),options(o),jobs(tasks),physicsSdk(std::move(provider)),log(o){
        if(!modules.empty()){
            extensions=std::make_unique<devices::Extensions>(modules);
            if(o.commands())control::Tape::validate(extensions->catalog());
            renderer.setInputs(extensions->sources());
        }
        open(o.ir,std::move(loaded));
    }
    // The worker goes away before any borrowed world input. Submitted frames
    // retain PhysicsRead, which owns the store, solver and SDK through the
    // renderer's retirement point. No whole-device drain is required here.
    ~Session(){realtime.reset();}
    entities::ImportContext imports()const{
        entities::ImportContext context{options.app,options.avatar,fs::current_path(),assets};
        context.inspectPackage=[](const fs::path& ir,const Program& program)->fs::path{
            if(program.shaderModule().empty())return {};
            auto folder=ir.parent_path()/".studio"/"pipelines"/program.shaderModule();
            validateShaders(program.shaderInterface(),folder);
            return folder;
        };
        return context;
    }
    void open(const fs::path& ir,std::optional<Program> loaded={}){
        auto start=Clock::now();
        Program next=loaded?std::move(*loaded):Program::read(ir);
        auto seq=Sequence::read(next);
        install(ir,std::move(next),std::move(seq),start);
    }
    // Only the admitted graph sections may differ. Count non-graph fields
    // independently so adding or removing a section cannot hide another edit.
    bool sameWorld(const Program& next,const entities::Candidate& staged)const{
        if(staged.loaded||!staged.sameUploads(cast)||!assets||!staged.assets||
           staged.assets->files!=assets->files)return false;
        return program.sameRuntime(next);
    }
    void resolveSampling(const Program& next,GraphPlan& plan,bridge::SceneSources::History& selection,
                         bool active,const PhysicsConfig& settings)const{
        if(!next.hasPresentation()&&options.interpolatePhysics)
            plan.sampling=gpu::compute::TemporalAsset::preset();
        ensure(!options.exact||!plan.sampling,"Presentation transform requires a non-exact display clock");
        selection.select(plan.sampling?&plan.sampling->plan():nullptr,active,settings.enablePad,settings.enableFluid);
    }
    struct Edit {
        bool outputs{},compute{},sampling{},constants{},reused{};
        bool applied()const noexcept{return outputs||compute||sampling||constants||reused;}
    };
    // Admit the entire graph transaction before publishing any part. An
    // explicit reload with no change still reopens the world as requested.
    Edit edit(Program& next,entities::Candidate* staged){
        if(!staged||!sameWorld(next,*staged))return {};
        auto& proposed=staged->initial.graph;
        auto selection=demand;
        resolveSampling(next,proposed,selection,bool(stream),cfg);
        Edit change{!proposed.sameOutputs(eval.graph),!proposed.sameCompute(eval.graph),
                    !proposed.sameSampling(eval.graph)};
        if(!next.shaderModule().empty())validateShaders(next.shaderInterface(),shaderDirectory);
        if(!change.applied()){
            if(next.sameSource(program))return {};
            // For example, an embedded sampling preset made explicit by TS.
            std::swap(program,next);
            return {.reused=true};
        }
        if(change.compute)
            selection.raw=proposed.compute&&bridge::SceneSources::validate(proposed.compute->plan(),
                                                           bool(stream),cfg.enablePad,cfg.enableFluid);
        // A different reader bound currently requires a new producer.
        if(selection.needsPair()!=demand.needsPair())return {};

        const bool single=int(change.outputs)+int(change.compute)+int(change.sampling)==1;
        if(single&&change.compute){
            if(renderer.updateConstants(proposed)){
                change.compute=false;
                change.constants=true;
            }else renderer.rebindCompute(proposed);
        }else if(single&&change.sampling)renderer.updateSampling(proposed);
        else if(!single||(!renderer.rebindOutputs(proposed.outputs)&&!renderer.rebindAlgorithms(proposed))){
            // A multi-section edit must never expose a half-updated plan.
            // Keep runtime overrides and install a single prepared render set.
            GraphPlan plan=eval.graph;
            plan.outputs=proposed.outputs;
            plan.algorithms=proposed.algorithms;
            plan.compute=proposed.compute;
            plan.sampling=proposed.sampling;
            try{
                renderer.prepareShaders(shaderDirectory,plan,pressure?options.spv:fs::path{});
                renderer.finishShaders(true);
            }catch(...){
                renderer.finishShaders(false);
                throw;
            }
        }
        eval.graph.outputs=proposed.outputs;
        eval.graph.algorithms=proposed.algorithms;
        eval.graph.compute=proposed.compute;
        eval.graph.sampling=proposed.sampling;
        demand=selection;
        std::swap(program,next); // Return the old CPU program to the reload reader.
        return change;
    }
    // CPU candidates own separate actor state. Device and physics changes
    // occur only on the owner after candidate construction has succeeded.
    // Return the old CPU document for off-thread disposal on a live reload.
    Program install(const fs::path& ir,Program next,Sequence seq,Clock::time_point start,
                 std::unique_ptr<entities::Candidate> prepared={}){
        if(epoch){
            const auto* previousPlan=program.runtime();
            const auto* proposed=next.runtime();
            ensure(bool(previousPlan)==bool(proposed)&&(!previousPlan||*previousPlan==*proposed),
                   "Changing a startup plan requires restarting playback");
        }
        if(!prepared)prepared=entities::Candidate::build(ir,next,imports(),{},&seq);
        auto& candidate=prepared->objects;
        const auto worldToken=candidate->world(); // also checks ownership
        auto& character=prepared->actor;
        auto& ensemble=prepared->cast;
        auto& initial=prepared->initial;
        initial.scene.showProxy=options.drawProxy;
        const bool changed=!character.sharesAsset(actor);
        const bool recast=!prepared->sameUploads(cast);
        auto& settings=initial.scene.physics;
        settings.frameSlots=Frames;settings.fixedDt=1.f/options.rate;
        settings.enableProfiling=options.profile;
        settings.warmLoads=!initial.scene.world->forces.empty();
        settings.warmDrives=!initial.scene.world->drives.empty();
        if(seq.support.reaction==Response::BodyDrives){
            const auto& world=candidate->layout();
            auto& selected=seq.support.selected;
            selected.resize(world.names.size());
            for(const auto& name:seq.support.actuators){
                const auto target=candidate->body(candidate->object(name));
                ensure(target&&target->drive<world.drives.size()&&
                       std::ranges::all_of(world.drives[target->drive].intervals,[](const auto& span){return span.drive.maxForce>0;}),
                       "Support requires a translation drive for "+name);
                selected.at(target->id)=1;
            }
        }else ensure(seq.support.reaction==Response::Contact||settings.enableHand,
                      "Measured support reaction requires a physical hand");
        settings.enableJointReports=log.traceJoints()||
            (seq.support.reaction!=Response::Contact&&seq.support.coupling>0);
        settings.enablePad|=options.pad;settings.enableFluid|=options.fluid;
        settings.backend=options.cpu?PhysicsBackend::Cpu:PhysicsBackend::VulkanDirect;
        // Prime the SDK's lazy device programs before the live clock starts.
        // The disposable world shares its pipeline cache, never its state.
        settings.prewarm=options.prewarm||(streaming()&&settings.backend==PhysicsBackend::VulkanDirect);
        ensure(!options.cpu||(!settings.enablePad&&!settings.enableFluid),"FEM and PBD require Vulkan Direct physics");
        bool exists=bool(epoch),needSimulation=initial.scene.world->simulate()||settings.enablePad||settings.enableFluid;
        if(needSimulation&&!physicsSdk.allowed())
            throw std::invalid_argument("Required world.physics port studio_solver_v1 disabled by project in "+pathText(ir));
        ensure(!seq.controls.take||(needSimulation&&seq.controls.take->rate==options.rate),
               "An input take requires a solver at the recorded rate");
        bridge::SceneSources::History selection;
        resolveSampling(next,initial.graph,selection,needSimulation,settings);
        if(initial.graph.compute)
            selection.raw=bridge::SceneSources::validate(initial.graph.compute->plan(),needSimulation,
                                        settings.enablePad,settings.enableFluid);
        bool stage=!exists||!program.sameStage(next);
        // A retained scene owns its calibrated probe until all replacement
        // resources succeed. Static vertex masks belong to the lead asset.
        const bool tactile=initial.scene.world->pressure.has_value();
        const bool maskChanged=tactile!=bool(pressure);
        std::unique_ptr<PressureProbe> trained;
        if(tactile&&(stage||recast)){
            trained=std::make_unique<PressureProbe>();
            ContactHand::preparePressure(*trained,character,settings);
            ensure(trained->ready()&&!trained->vertices().empty(),"Hand pressure requires a supported right hand and sphere");
        }
        // Calibration can reject a rig and builds CPU-side support vectors.
        // Do it before touching device resources or replacing active actors.
        std::optional<ContactHand> calibrated;
        if(changed||stage){
            auto& table=calibrated.emplace();
            // Offline probes classify actual vertices even without a solver.
            if(settings.enableHand||!options.probes.empty())table.calibrate(character,settings);
        }
        auto folder=next.shaderModule().empty()?options.spv:ir.parent_path()/".studio"/"pipelines"/next.shaderModule();
        if(options.samples)initial.graph.samples=options.samples;
        auto& before=eval.graph.filters;
        auto& after=initial.graph.filters;
        const bool rewired=bool(before)!=bool(after)||(before&&after&&*before!=*after);
        const bool outputsChanged=!initial.graph.sameOutputs(eval.graph);
        const bool replaceShaders=!exists||folder!=shaderDirectory||initial.graph.samples!=eval.graph.samples||
                                  rewired||outputsChanged||maskChanged||!initial.graph.sameCompute(eval.graph)||
                                  !initial.graph.sameSampling(eval.graph);
        // A compatible edit retains the already admitted pipelines and reads
        // no shader files here. Never use the importer's observation to admit
        // a replacement that will read its modules from disk again.
        if(!next.shaderModule().empty()&&(replaceShaders||prepared->checkedPackage!=folder))
            validateShaders(next.shaderInterface(),folder);
        auto incoming=std::make_unique<FixedWorld>(next,initial,seq,character,prepared->graph,std::move(prepared->behaviors),
                                                  worldToken,epoch+1,epoch?0:options.seek,shown.totals);
        auto edits=incoming->prepareView();
        devices::Extensions::Candidate registrations;
        if(extensions)registrations=extensions->stage(candidate->registry(),epoch+1,options.rate,bool(seq.controls.take)||!options.commandReplay.empty());
        auto tasks=presentation::compile(*incoming,ensemble,needSimulation&&streaming(),tactile,extensions.get());
        auto submitPlan=submission::compile(!streaming()&&(needSimulation||seq.support.enabled)&&options.pipelineSimulation);
        const auto ready=Clock::now();
        if(replaceShaders)renderer.prepareShaders(folder,initial.graph,tactile?options.spv:fs::path{});
        const auto compiled=Clock::now();
        auto solved=compiled;
        // Allocate the replacement in a distinct scene. A rejected upload
        // must leave the currently displayed tick and all its leases intact.
        std::unique_ptr<SimulationStream> nextPhysics;
        try{
            if(needSimulation)nextPhysics=preparePhysics(settings,selection.needsPair());
            solved=Clock::now();
            if(recast||stage){
                const auto change=!stage?AssetUpdate::Actors:
                    recast||maskChanged?AssetUpdate::All:AssetUpdate::Stage;
                renderer.load(ensemble.members,initial.scene,jobs,change,
                    trained?trained->vertices():std::span<const uint32_t>{});
            }else renderer.flush();
        }catch(...){
            if(replaceShaders)renderer.finishShaders(false);
            throw;
        }
        const auto loaded=Clock::now();
        if(replaceShaders)renderer.finishShaders(true);
        const auto activated=Clock::now();
        shaderDirectory=std::move(folder);
        stopRealtime();
        activatePhysics(std::move(nextPhysics));
        const auto started=Clock::now();
        // A named rigid visual can be drawn from the solver buffer. Hand IK,
        // gaze, built-in prop occlusion and contact rules consume host data.
        deviceOutput=needSimulation&&!settings.enableHand&&!settings.enableProp&&
            !initial.scene.world->requireHost&&!options.hostState&&options.solidAudit.empty()&&
            options.stageAudit.empty()&&options.digitAudit.empty()&&!options.cpu&&!next.hasReactions()&&
            !incoming->requiresHost();
        cfg=settings;
        demand=selection;
        actor=std::move(character);
        cast=std::move(ensemble);cast.members[0].character=&actor;
        if(recast||stage)pressure=std::move(trained);
        compression={};
        if(calibrated)contact=std::move(*calibrated);
        state={};
        state.contacts.valid=true;
        contact.reset();
        pressureAuthored=initial.rightOrient||initial.rightCurl;
        if(pressure)for(int digit=0;digit<5;++digit)pressureAuthored|=prepared->graph.hasFingerTrack(false,digit);
        graph=std::move(prepared->graph);assets=std::move(prepared->assets);
        std::swap(program,next);eval=std::move(initial);
        sequence=std::move(seq);
        if(extensions)extensions->activate(std::move(registrations));
        objects=std::move(candidate);
        presentationTasks=std::move(tasks);
        submitTasks=std::move(submitPlan);
        fixedWorld=std::move(incoming);
        shown.properties=std::move(edits);
        // Full installation invalidates the old transport and all held edges.
        ++epoch;
        clearPresentation();
        if(options.prewarmFrames&&epoch==1){
            auto prepare=Clock::now();
            renderer.prepareFrames(cast.members,eval.scene,eval.graph);
            std::cout<<"warmup_render_slots="<<Frames<<" frame_buffers_ms="<<millis(prepare)<<"\n";
        }
        const auto done=Clock::now();
        loadMs=millis(start,done);
        if(options.profile)
            std::printf("world_install epoch=%llu setup_ms=%.5f shaders_ms=%.5f physics_ms=%.5f "
                        "assets_ms=%.5f outputs_ms=%.5f solver_switch_ms=%.5f publish_ms=%.5f "
                        "shaders=%u physics=%u assets=%u\n",
                        static_cast<unsigned long long>(epoch),millis(start,ready),millis(ready,compiled),
                        millis(compiled,solved),millis(solved,loaded),millis(loaded,activated),
                        millis(activated,started),millis(started,done),unsigned(replaceShaders),
                        unsigned(needSimulation),unsigned(recast||stage));
        std::cout<<"entity_world="<<worldToken<<" actors="<<objects->actorCount()
                 <<" imports="<<prepared->loaded<<" reused="<<prepared->reused
                 <<" import_background="<<(prepared->producer!=std::this_thread::get_id())
                 <<" prepare_assets_ms="<<prepared->milliseconds<<'\n';
        std::cout<<"program="<<std::quoted(pathText(ir))<<" tracks="<<program.trackCount()<<" keys="<<program.keyCount()
                 <<" publication="<<(!needSimulation?"inactive":deviceOutput?"device":"interactive")<<" graph="<<program.summary()<<" load_ms="<<loadMs<<"\n";
        return next;
    }
    void clearPresentation(){
        activeWorld=objects->world();
        shown.events.count=0;
        shown.feedback={};
        shown.cut=false;
        fixedWorld->publish(shown);
        historyCut=true;
        if(stream&&streaming()){
            auto bindings=fixedContext();
            bindings.realtime=true;
            const uint64_t end=options.loop?timeTick(sequence.duration,options.rate):UINT64_MAX;
            if(options.profile&&!options.metrics.empty()&&!stepTrace)
                stepTrace=std::make_unique<RealtimeTrace>();
            realtime=std::make_unique<RealtimeWorld>(bindings,*fixedWorld,options.profile,
                                                      !options.inputLog.empty()||recording,end,stepTrace.get());
        }
    }
    void reset(){
        stopRealtime();
        renderer.flush();
        // Release the session's receipt before testing for external readers.
        pipeline.discard();
        if(stream){
            const auto result=options.prepareLoop?stream->rewindLoop():stream->reset(cfg);
            if(result==PhysicsCommitStatus::ReaderPressure)activatePhysics(preparePhysics(cfg,demand.needsPair()));
            else ensure(result==PhysicsCommitStatus::Published,"Cannot reset a busy simulation");
        }
        objects->reset();
        if(extensions)extensions->activate(extensions->stage(objects->registry(),epoch+1,options.rate,bool(sequence.controls.take)||!options.commandReplay.empty()));
        state={};state.contacts.valid=true;
        contact.reset();
        ++epoch;
        fixedWorld->reset(sequence,objects->world(),epoch);
        clearPresentation();
    }
    FixedContext fixedContext() {
        return {sequence,cast.direction,cfg,stream.get(),log,options.rate,epoch==1?options.seek:0,
                epoch,deviceOutput,demand.needsPair()};
    }
    SimulationSource simulationSource(){
        return {fixedContext(),activeWorld,*fixedWorld,realtime.get(),history,shown,state,contact,historyCut,recording};
    }
    void submit(Measure& current,std::optional<StepWindow> next,const Inputs& fixed,submission::Output output){
        ensure(!realtime||!next,"Two simulation clocks were selected");
        if(!submitTasks->advance||(next&&next->tick<=shown.tick))next.reset();
        // The owner freezes the selected headers after system dispatch.
        // Rendering consumes their bytes before the synchronous task group
        // returns. In-flight frames retain only their own upload pages.
        if(extensions){
            auto selected=renderer.requestedInputs();
            if(!selected.empty())output.records=extensions->capture(selected,activeWorld,epoch,current.version);
        }
        submitTasks->run(jobs,pipeline,current,epoch,next,
                         {simulationSource(),fixed,renderer,cast.members,output,current});
    }
    PreparedSnapshot finishCycle(const Inputs& held,Measure& m){
        ensure(options.loop,"Loop boundary outside loop playback");
        return advanceTo(held,m,sequence.duration,true);
    }
    // A fixed boundary can fall between displays. Only a retiring sample
    // seals recorded input, and no rendering or camera work is implied.
    PreparedSnapshot advanceTo(const Inputs& held,Measure& m,double until,bool retiring){
        ensure(!pipeline.ready(),"Time boundary with pending forecast");
        const auto target=StepWindow::sample(until,options.rate);
        PhysicsRead read;
        if(realtime){
            ensure(realtime->primed(),"Closing an unstarted writer");
            realtime->sample(target,held,false,historyCut,shown,m,read,recording,retiring);
        }else{
            auto source=simulationSource();
            auto inputs=history.begin(held,epoch,options.samplesLiveInput());
            source.simulate(target,inputs,m,read);
            source.writer.publish(shown);
            if(retiring&&sequence.controls.take)source.writer.finishTimeline(source.fixed,held,shown,until);
            history.finish(inputs,stream||sequence.support.enabled,m.costs);
        }
        ensure(shown.matches(activeWorld,epoch,read),"Invalid final publication");
        return {shown.version,target,std::move(read)};
    }
    DrawState frame(const StepWindow& target,Inputs& inputs,Measure& m,float aspect,const StereoView* headset,
                    const PreparedSnapshot* selected=nullptr){
        ensure(target.rate==options.rate,"Presentation and world rates differ");
        return presentation::sample(*presentationTasks,jobs,{simulationSource(),pipeline,program,eval,
            actor,graph,cast,leftInput,rightInput,pressure.get(),compression,pressureAuthored,demand,options,
            sampleCamera,focusDistance,headsetActive,inputs,m,target,aspect,headset,selected,extensions.get()});
    }
};
} // namespace studio
