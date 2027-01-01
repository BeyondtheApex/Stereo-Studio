#pragma once
#include "Contact.hpp"
#include "Cast.hpp"
#include "RealtimeWorld.hpp"
#include "SimulationPipeline.hpp"
#include "bridge/SceneSources.hpp"
#include "jobs/Schedule.hpp"
#include "devices/Extensions.hpp"

namespace studio {

// The fixed producer has exclusive access to the writer. A realtime
// presentation only selects a published version and offers observations.
struct SimulationSource {
    FixedContext fixed;
    uint64_t world;
    FixedWorld& writer;
    RealtimeWorld* realtime;
    InputHistory& history;
    FixedPublication& shown;
    PhysicsState& state;
    ContactHand& contact;
    bool& historyCut;
    InputLog* recording;

    void receive(const PhysicsRead& read,Measure& m){
        ensure(shown.matches(world,fixed.epoch,read),"Fixed values and solver publication differ");
        if(read)state=read->state;
        contact.accept(shown.contact);
        historyCut|=std::exchange(shown.cut,false);
        describeSimulation(m,fixed.epoch,shown,state,fixed.cfg,fixed.rate,fixed.stream!=nullptr);
    }
    void simulate(const StepWindow& target,InputWindow inputs,Measure& m,PhysicsRead& read){
        writer.advance(fixed,target,inputs,history,historyCut,m,read,
            [&](uint64_t world,double at,uint64_t tick,const HandIntent& input){
                if(recording)recording->fixed(world,at,tick,input);
            });
        stampSimulation(m,fixed.epoch,writer.completedTick());
    }
};

// An independent consumer may pose an already selected publication.
// Keep the raw lease and its exact logical identity together. This receipt
// cannot be rebound after another publication, a reset or a reload.
struct PreparedSnapshot {
    resources::Version version;
    StepWindow time;
    PhysicsRead raw;
};

// References span a single joined invocation. They are rebound after every
// activation. No registered task holds the scene, a member address or a
// reference to data that may be destroyed by a reload.
struct PresentationSample {
    SimulationSource world;
    SimulationPipeline& receipts;
    Program& program;
    Evaluation& eval;
    Character& actor;
    Animation& graph;
    Cast& cast;
    HandIntent& leftInput;
    HandIntent& rightInput;
    PressureProbe* pressure;
    PressureResult& compression;
    bool pressureAuthored;
    const bridge::SceneSources::History& demand;
    const Options& options;
    Camera& camera;
    float& focusDistance;
    bool& headsetActive;

    Inputs& inputs;
    Measure& m;
    StepWindow target;
    float aspect;
    const StereoView* headset;
    const PreparedSnapshot* selected{};
    devices::Extensions* extensions{};
    const double t=target.at;
    Clock::time_point start=Clock::now();

    InputWindow observations=world.history.begin(inputs,world.fixed.epoch,
        !selected&&!world.realtime&&options.samplesLiveInput());
    std::span<const uint16_t> ordered{};
    PhysicsRead read,rawPrevious;
    PhysicsBracket interval;
    std::optional<PhysicsState> interpolated;
    const PhysicsState& presentation=demand.controlPair()?interpolated.emplace():world.state;
    Clock::time_point directing{};
    Direction::Source source()const {
        return {cast.members,presentation,read,m.targetReads,interval};
    }
    // The history window refers to these levels, never to a separate copy.
    // Recorded observations and already selected closing samples are final.
    void transform(uint32_t id){
        const bool live=!selected&&!world.fixed.sequence.controls.take&&!options.exact&&!options.pipelineSimulation;
        extensions->transform(id,inputs,world.shown,m.frame,t,live);
    }
    void useSelection(){
        ensure(selected->version==world.shown.version&&selected->time==target&&!receipts.ready(),
               "Stale prepared snapshot");
        read=selected->raw;
        world.receive(read,m);
    }
    void sampleFixed() {
        if(selected)return useSelection();
        if(!receipts.consume(m,world.fixed.epoch,target,read))world.simulate(target,observations,m,read);
        // Until this exact clock boundary the writer owns the next levels
        // and pending edges. Recording never changes the displayed snapshot.
        ensure(world.writer.completedTick()==m.tick&&m.tick==target.tick,"Stale fixed-step receipt");
        world.writer.publish(world.shown);
        world.receive(read,m);
    }
    void sampleLive() {
        if(selected)return useSelection();
        auto& live=*world.realtime;
        if(!live.primed()){
            Inputs initial=t<=1.e-9?inputs:Inputs{};
            initial.desktop.timestamp=0;
            live.prime(initial,world.shown,world.recording);
        }
        live.sample(target,inputs,options.paused,world.historyCut,world.shown,m,read,world.recording);
        world.receive(read,m);
    }
    void prepare() {
        const auto stamp=Clock::now();
        program.prepare(float(m.animationSeconds),eval);
        m.prepareMs=millis(stamp);
    }
    jobs::Extent roleCount()const{return {uint32_t(cast.roles.size()),1};}
    void sampleRoles(uint32_t a,uint32_t b,uint32_t) {
        for(auto i=a;i<b;++i)cast.roles[i].sample(m.animationSeconds,cast.direction.sampleBase(i+1),
            world.shown.properties.edits(i+1));
    }
    // One tick of explicitly requested display latency. Contact and control
    // edges keep the latest solved pose. Animation and event clocks do not move.
    PhysicsBracket displayInterval(const PhysicsRead& published) const {
        const auto& sequence=world.fixed.sequence;
        const auto stream=world.fixed.stream;
        const auto& state=world.state;
        const auto& shown=world.shown;
        if(!published)return {};
        if(!demand.needsPair() || options.paused)return {PhysicsMatch::Exact};
        if(world.historyCut || rightInput.source!=Owner::Timeline || leftInput.source!=Owner::Timeline ||
           state.grabbed || state.contacts.handTable || state.contacts.handProp ||
           state.contacts.bodyId!=noBody)return {PhysicsMatch::Discontinuous};
        const auto fraction=target.phase(shown.tick);
        auto pair=world.realtime?world.realtime->interval(published,fraction):stream->presentation(published,fraction);
        if(pair.match!=PhysicsMatch::Between)return pair;
        if(demand.controlPair()&&cast.direction.needsHost(sequence,shown.tick,options.rate)){
            for(auto id:cast.direction.publishedBodies())if(!pair.a->hasPose(id)||!pair.b->hasPose(id))
                return {PhysicsMatch::Gap};
        }
        if(!std::ranges::any_of(published->buffers,[](const auto& b){return b.buffer!=VK_NULL_HANDLE;}))
            return {PhysicsMatch::Empty};
        return pair;
    }
    void solveLead(){
        const auto& cfg=world.fixed.cfg;
        if(read&&cfg.enableHand)world.contact.solve(actor,graph,eval,presentation,&*read,
            !rightInput.orientation&&!eval.rightOrient,&interval,m.costs?&m.costs->simulation.contactReads:nullptr);
        else graph.update(actor,eval.pose);
    }
    void lead() {
        const auto& sequence=world.fixed.sequence;
        const auto& cfg=world.fixed.cfg;
        const auto& shown=world.shown;
        const auto& state=world.state;
        auto before=Clock::now();
        program.finish(eval,shown.properties.edits());
        auto& cfgScene=eval.scene;auto& p=eval.pose;
        sequence.controls.display(t,target.tick,inputs,{cfgScene.target,cfgScene.grip},rightInput,leftInput);
        const auto& control=rightInput;
        if(interpolated)*interpolated=state;
        interval=displayInterval(read);
        if(m.costs)m.costs->presentation.record(read,interval,t,options.rate,demand.sampled);
        if(interval.match==PhysicsMatch::Between&&!interpolated){
            // A raw history reader or a non-rigid kernel can hold the
            // lower endpoint without retiming IK, control or gaze.
            rawPrevious=std::move(interval.a);
            interval.b.reset();
            interval.match=PhysicsMatch::Exact;
        }
        if(interval.match==PhysicsMatch::Between){
            if(const auto hand=interval.handPose()){
                interpolated->hand.position=hand->position;interpolated->hand.rotation=hand->rotation;
            }
            if(const auto body=interval.bodyPose(propBody)){
                interpolated->prop.position=body->position;interpolated->prop.rotation=body->rotation;
            }
        }
        m.leftOwner=uint32_t(leftInput.source);
        if(leftInput.hand){
            p.leftTarget=leftInput.position;p.leftWeight=leftInput.weight;p.leftGrip=std::lerp(p.leftGrip,leftInput.grip?.62f:.06f,leftInput.weight);
            if(leftInput.orientation){p.leftRotation=leftInput.rotation;p.leftRotationWeight=leftInput.weight;}
        }else{
            leftInput.position=p.leftTarget;leftInput.grip=p.leftGrip>.5f;
        }
        m.leftGrip=p.leftGrip;
        m.time=float(t);m.target=control.position;m.grip=control.grip;m.owner=uint32_t(control.source);
        m.inputSeconds=control.timestamp;
        m.inputAgeMs=std::max(0.,(t-control.timestamp)*1000.);
        p.rightTarget=cfg.enableHand?presentation.hand.position:m.target;
        if(control.hand)p.rightWeight=cfg.enableHand?1.f:control.weight;
        if(control.orientation){p.rightRotation=control.rotation;p.rightRotationWeight=control.weight;}
        if(sequence.support.enabled)shown.motion.apply(p);
        if(!eval.rightCurl)p.rightGrip=(state.grabbed||(!cfg.enableHand&&control.hand&&control.grip))?.56f:.06f;
        if(!eval.customLook){
            if(cfg.enableProp)p.lookTarget=presentation.prop.position;
            else if(cfg.enableHand)p.lookTarget=presentation.hand.position;
            else p.lookWeight=0;
        }
        if(!cast.direction.delayed(0))solveLead();
        else if(cast.direction.sampleBase(0))graph.update(actor,p);
        m.motion=millis(before)+m.prepareMs;
    }
    void direct(){
        m.jobsMs=millis(start);
        directing=Clock::now();
        cast.direct(ordered,source(),actor,graph,eval,m.animationSeconds,
            world.fixed.cfg.enableHand||rightInput.source!=Owner::Timeline,
            leftInput.source!=Owner::Timeline,[this]{solveLead();});
    }
    void attention(){cast.attention(source(),actor,m.animationSeconds);}
    void compress() {
        const auto& cfgScene=eval.scene;
        const auto& setup=*cfgScene.world->pressure;
        compression=world.contact.pressure(actor,*pressure,presentation,world.fixed.cfg,
            rightInput.source!=Owner::Timeline||rightInput.orientation||pressureAuthored||
            eval.rightOrient||eval.rightCurl,setup.strength*cfgScene.pressureScale,setup.preload);
    }
    void prepareView() {
        auto& cfgScene=eval.scene;
        const auto& input=inputs.desktop;
        camera=cfgScene.camera;
        camera.yaw+=input.yaw;camera.pitch=std::clamp(camera.pitch+input.pitch,-1.54f,1.54f);
        camera.distance=std::clamp(camera.distance*input.zoom,.18f,40.f);
        if(options.ipd>=0)camera.ipd=float(options.ipd);
        focusDistance=cfgScene.look.focus;
        headsetActive=bool(headset);
        if(!headsetActive)cast.direction.frame(m.animationSeconds,source(),camera,focusDistance);
        cfgScene.look.style=world.shown.feedback.style<0?input.style:world.shown.feedback.style;
    }
    DrawState finish(){
        m.palm=actor.rightHand();m.leftPalm=actor.leftHand();
        if(world.state.gpu.deviceSolved)m.targetBytes=m.targetReads*sizeof(RigidPose);
        DrawState draw{&eval.scene,headset?*headset:camera.views(aspect),&eval.graph,presentation,
            float(m.animationSeconds),world.fixed.cfg.fixedDt,m.version,world.historyCut,focusDistance,
            compression.packet.active()?&compression.packet:nullptr,std::move(read),
            std::move(rawPrevious?rawPrevious:interval.a),float(interval.alpha)};
        draw.sceneCamera=camera;
        const auto& feedback=world.shown.feedback;
        draw.exposureOffset=inputs.desktop.exposure+feedback.pulse+feedback.exposureOffset;
        draw.controlPair=demand.controlPair();
        if(!world.realtime&&!selected)world.history.finish(observations,world.fixed.stream||world.fixed.sequence.support.enabled,m.costs);
        world.historyCut=false;
        m.motion+=millis(directing);
        m.poseWallMs=millis(start);
        return draw;
    }
};

using PresentationTasks=jobs::Schedule<PresentationSample>;

namespace presentation {
// Each provider registers only its own products and storage. A system may
// register before its producer. Cross-system ordering comes from the ports.
inline void simulation(PresentationTasks& tasks,const FixedWorld& writer,bool live,devices::Extensions* extensions) {
    using namespace jobs;
    Task acquire{live?"acquire":"simulate",{},{"world.levels"},
                 {write("world.snapshot"),write("controls")}};
    if(extensions)for(auto id:extensions->before()){
        auto name="native."+std::string(extensions->name(id));
        tasks.task<&PresentationSample::transform>({name,std::move(acquire.inputs),{name},
            {read("world.snapshot"),write("controls")},Affinity::Owner},id);
        acquire.inputs={std::move(name)};
    }
    if(writer.affectsRoles()){
        acquire.outputs.emplace_back("role.edits");
        acquire.storage.push_back(write("role.edits"));
    }
    if(live){
        acquire.affinity=Affinity::Owner;
        tasks.task<&PresentationSample::sampleLive>(std::move(acquire));
    }else{
        acquire.storage.push_back(write("world.writer"));
        tasks.task<&PresentationSample::sampleFixed>(std::move(acquire));
    }
}

inline void animation(PresentationTasks& tasks,const Cast& actors) {
    using namespace jobs;
    using Work=PresentationSample;
    tasks.task<&Work::prepare>({"prepare",{},{"curves"},{read("program"),write("evaluation")}});
    if(!actors.roles.empty())
        tasks.range<&Work::sampleRoles,&Work::roleCount>({"roles",{},{"poses.roles"},
            {read("role.edits"),write("roles")},Affinity::Any,{"role.edits"}});
    tasks.task<&Work::lead>({"lead",{"curves","world.levels"},{"poses.lead"},
        {read("program"),write("evaluation"),read("world.snapshot"),write("controls"),write("lead")}});
    tasks.task<&Work::direct>({"direct",{"poses.lead"},{"poses.directed"},
        {read("world.snapshot"),write("evaluation"),write("lead"),write("roles"),write("targets")},
        Affinity::Any,{"poses.roles"}});
    if(!actors.gazes.empty())
        tasks.task<&Work::attention>({"attention",{"poses.directed"},{"poses.gaze"},
            {read("world.snapshot"),write("lead"),write("roles"),write("targets")}});
}

inline void views(PresentationTasks& tasks,bool compression) {
    using namespace jobs;
    tasks.task<&PresentationSample::prepareView>({"view",{"poses.directed"},{"view"},
        {read("world.snapshot"),read("lead"),read("roles"),write("targets"),write("style"),write("camera")},
        Affinity::Any,{"poses.gaze"}});
    if(compression)
        tasks.task<&PresentationSample::compress>({"pressure",{"poses.directed"},{"pressure"},
            {read("world.snapshot"),read("controls"),read("lead"),write("pressure")},
            Affinity::Any,{"poses.gaze"}});
}

inline std::unique_ptr<PresentationTasks> compile(const FixedWorld& writer,const Cast& actors,bool live,bool pressure,
                                                  devices::Extensions* extensions=nullptr) {
    auto tasks=std::make_unique<PresentationTasks>();
    animation(*tasks,actors);
    views(*tasks,pressure);
    simulation(*tasks,writer,live,extensions);
    tasks->compile();
    return tasks;
}
inline DrawState sample(PresentationTasks& tasks,Jobs& jobs,PresentationSample&& frame){
    const auto& sequence=frame.world.fixed.sequence;
    frame.m.animationSeconds=sequence.animation(frame.t);
    frame.ordered=frame.cast.direction.schedule(frame.m.animationSeconds);
    const auto roles=uint32_t(frame.cast.roles.size());
    frame.m.actorCount=roles+1;
    // Existing crossover measured in tests/jobs/measure.py. It affects
    // worker admission only. Serial dispatch uses the identical graph.
    const bool solve=frame.world.fixed.stream||sequence.support.enabled;
    const auto mode=frame.options.parallel||(roles&&(solve||roles>=3))?
        Jobs::Mode::Automatic:Jobs::Mode::Serial;
    tasks.dispatch(jobs,frame,mode,frame.m.costs?&frame.m.costs->jobs:nullptr);
    return frame.finish();
}
} // namespace presentation
} // namespace studio
