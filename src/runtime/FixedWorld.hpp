#pragma once
#include "Behaviors.hpp"
#include "BodyMotion.hpp"
#include "Contact.hpp"
#include "Direction.hpp"
#include "DynamicsLog.hpp"
#include "ForceWindows.hpp"
#include "SimulationInput.hpp"
#include "resources/Simulation.hpp"
#include "World.hpp"
#include <memory>
#include <utility>

namespace studio {

struct StepTotals {
    uint64_t grabs{},drops{},enter{},invalid{},steps{};
    float peakHeight{},minY=10;
    void observe(const PhysicsState& state)noexcept{
        grabs+=state.justGrabbed;
        drops+=state.justReleased;
        enter+=state.contacts.entered;
        invalid+=state.contacts.sampled&&!state.contacts.valid;
        peakHeight=std::max(peakHeight,state.prop.position.y);
        minY=std::min(minY,state.hand.position.y);
        ++steps;
    }
};

inline void stampSimulation(Measure& m,uint64_t epoch,uint64_t tick){
    m.tick=tick;
    m.version=PresentationId::pack(epoch,m.frame);
}

// The first fixed tick that actually read a level can be later than the
// wall-clock acknowledgement or the first presentation observing it.
struct FixedInput {
    wire::RuntimeStamp input{};
    uint64_t firstTick{},lastTick{};
    bool pressed{},cancelled{};
    void observe(uint64_t tick,const HandIntent& chosen)noexcept{
        if(!chosen.origin.source)return;
        if(input!=chosen.origin||pressed!=chosen.grip||cancelled!=chosen.cancelled)
            *this={chosen.origin,tick,tick,chosen.grip,chosen.cancelled};
        lastTick=tick;
    }
};

// PhysicsRead carries the matching immutable device ranges and host levels.
// These are the remaining display values. Persistent levels overwrite older
// levels. Edges move once even if several ticks cross the display boundary.
struct FixedPublication {
    // ECS and raw solver streams have independent generations. A command
    // between two steps can publish new levels against the same raw sample.
    resources::Version version{},raw{};
    FixedInput solved;
    uint64_t tick{};
    bool matches(uint64_t world,uint64_t epoch,const PhysicsRead& read)const noexcept{
        return version&&version.world==world&&version.generation==epoch&&
               raw==resources::publication(read).version&&(!read||tick==read->state.tick);
    }
    BalancePose motion;
    ContactMemory contact;
    StepTotals totals;
    EventState feedback;
    bool cut{};
    Behaviors::View properties;
    EventBatch events;

    void levels(uint64_t step,const BalancePose& body,const ContactMemory& hand,
                const StepTotals& counters,EventState& effects,bool& history,EventBatch& edges) noexcept{
        tick=step;
        motion=body;
        contact=hand;
        totals=counters;
        effects.capture|=feedback.capture;
        feedback=effects;
        effects.capture=false;
        cut|=std::exchange(history,false);
        edges.transfer(events);
    }
    void deliver(FixedPublication& destination)noexcept{
        destination.version=version;
        destination.raw=raw;
        destination.solved=solved;
        destination.levels(tick,motion,contact,totals,feedback,cut,events);
        destination.properties.accept(properties);
    }
};

// All references are bound for one world and remain valid until the writer
// is stopped. The changing camera, renderer, input device, role poses, presentation
// evaluation and mutable Options are deliberately outside this dependency set.
struct FixedContext {
    const Sequence& sequence;
    const Direction& direction;
    const PhysicsConfig& cfg;
    SimulationStream* stream;
    DynamicsLog& log;
    double rate,seek;
    uint64_t epoch;
    bool deviceOutput,interpolate,realtime{};
};

class FixedWorld final {
    Program program;
    Evaluation fixedEval;
    std::optional<Character> actor;
    Animation graph;
    BodyMotion motion;
    ContactMemory contact;
    Signals signals;
    TimelineCursor committed{};
    Behaviors::Status commands{};
    std::unique_ptr<Behaviors> behaviors;
    std::vector<BodyDrive> drives;
    std::vector<JointReaction> reactions;
    std::vector<BodyLoad> loads;
    std::vector<size_t> active;
    size_t windows{};
    StepTotals totals;
    PhysicsState state;
    EventState feedback;
    bool historyCut=true;
    uint64_t tick{};
    resources::Version published{},raw{};
    FixedInput solved;
    std::unique_ptr<InputReplay> replay;

public:
    FixedWorld(const Program& admitted,const Evaluation& initial,const Sequence& sequence,
               const Character& lead,const Animation& animation,std::unique_ptr<Behaviors> rules,
               uint64_t token,uint64_t epoch,double seek,const StepTotals& previous):
        program(admitted.retain()),fixedEval(initial),behaviors(std::move(rules)),totals(previous){
        if(sequence.support.enabled){
            actor.emplace(lead.instance());
            graph=animation.bind(*actor);
        }
        const auto& world=*initial.scene.world;
        drives.reserve(world.drives.size());
        reactions.reserve(world.drives.size()+2);
        loads.reserve(world.forces.size());
        active.reserve(world.forces.size());
        signals.behaviors=behaviors.get();
        if(sequence.controls.take)replay=std::make_unique<InputReplay>();
        reset(sequence,token,epoch,seek);
    }
    FixedWorld(const FixedWorld&)=delete;
    FixedWorld& operator=(const FixedWorld&)=delete;
    bool affectsRoles()const noexcept{return behaviors&&behaviors->affectsRoles();}
    bool requiresHost()const noexcept{return behaviors&&behaviors->requiresHost();}
    Behaviors::View prepareView()const{return behaviors?behaviors->makeView():Behaviors::View{};}
    void reset(const Sequence& sequence,uint64_t token,uint64_t epoch,double seek=0){
        published={token,epoch,0};raw={};solved={};
        if(replay)*replay={};
        contact={};
        state={};
        state.contacts.valid=true;
        signals.reset();committed={};commands={};
        motion.reset(sequence.support);
        tick=windows=0;
        active.clear();
        drives.clear();
        reactions.clear();
        loads.clear();
        feedback={};
        historyCut=true;
        if(behaviors)behaviors->reset(token,epoch,seek);
    }
    uint64_t completedTick()const noexcept{return tick;}
    void publish(FixedPublication& out) noexcept{
        ++published.sequence;
        out.version=published;
        out.raw=raw;
        out.solved=solved;
        out.levels(tick,motion.pose(),contact,totals,feedback,historyCut,signals);
        committed=signals;
        if(behaviors){
            behaviors->publish(out.properties);
            commands=behaviors->status;
        }
    }

    void boundary(const FixedContext& context,InputWindow window,double at,uint64_t step,
                  uint64_t eligible,bool& cut,bool& capture){
        const auto& sequence=context.sequence;
        signals.firstInputTick=eligible;
        signals.cross(sequence,window,at,context.epoch,context.rate,cut,capture,context.seek);
        signals.ownership(sequence.controls.owner(at,window.now),context.epoch,step,at);
        signals.ownership(sequence.controls.owner(at,window.now,true),context.epoch,step,at,true);
        if(behaviors)capture|=behaviors->capture();
    }

    // Retirement is terminal. There is no future input in this epoch.
    // A late writer contributes neither a raw lease nor speculative contact
    // events. Authored boundaries still run against the committed view.
    void finishTimeline(const FixedContext& context,const Inputs& held,FixedPublication& out,double until){
        ensure(out.version==published&&out.version.generation==context.epoch,
               "Timeline retirement requires the latest committed publication");
        if(tick!=out.tick){
            signals.reset(committed);
            if(behaviors)behaviors->restore(out.properties,commands);
        }
        auto& sequence=context.sequence;
        const auto* played=sequence.controls.take?sequence.controls.take->at(out.tick):nullptr;
        boundary(context,played?*played:held,until,out.tick,0,out.cut,out.feedback.capture);
        signals.transfer(out.events);
        if(behaviors)behaviors->publish(out.properties);
        ++published.sequence;
        out.version=published;
    }

    template<class Record>
    void advance(const FixedContext& context,const StepWindow& target,InputWindow inputs,InputHistory& history,
                 bool cut,Measure& m,PhysicsRead& read,Record&& record){
        auto before=Clock::now();
        const auto& [sequence,direction,cfg,stream,log,rate,seek,epoch,deviceOutput,interpolate,realtime]=context;
        const Physics* solver=stream?&stream->solver():nullptr;
        const auto t=target.at;
        const auto limit=target.tick;
        ensure(published.generation==epoch&&published.sequence!=UINT64_MAX&&
               rate==target.rate&&limit>=tick,"Regressing or incompatible simulation clock");
        historyCut|=cut;
        // Offline takes normally have boundaries between fixed steps. A
        // recording of an independent writer has a boundary per step, even
        // when the new display consumes zero or several steps at a time.
        auto visit=[&](InputWindow window,double at){
            boundary(context,window,at,tick,(solver||sequence.support.enabled)?tick+1:0,
                     historyCut,feedback.capture);
        };
        if(replay&&std::exchange(replay->initial,false))
            visit(sequence.controls.take->polls.front().value,0);
        auto& inputHistory=replay?replay->pending.history:history;
        bool moved=false;
        if(!solver&&!sequence.support.enabled)tick=limit;
        const auto& spans=fixedEval.scene.world->forces;
        const auto& lanes=fixedEval.scene.world->drives;
        while(tick<limit){
            double start=double(tick)/rate;
            double at=double(++tick)/rate;
            const auto observation=replay?replay->step(*sequence.controls.take,tick,epoch,historyCut):inputs;
            const double local=sequence.animation(at);
            program.prepare(float(local),fixedEval);
            // Markers crossed here can alter the current solver input.
            if(behaviors)signals.firstInputTick=tick;
            signals.cross(sequence,observation,at,epoch,rate,historyCut,feedback.capture,seek);
            program.finish(fixedEval,behaviors?behaviors->edits():Overrides{});
            const auto input=inputHistory.fixed(observation,sequence.controls,
                {fixedEval.scene.target,fixedEval.scene.grip},at,m.costs);
            // Edges emitted by the solve can first affect the next input.
            if(behaviors)signals.firstInputTick=tick+1;
            solved.observe(tick,input);
            record(epoch,at,tick,input);
            if(!spans.empty())sampleForces(spans,start,at,rate,windows,active,loads);
            if(solver){
                auto output=PhysicsOutput::Interactive;
                const bool publish=tick==limit||(interpolate&&tick+1==limit);
                const bool targets=publish&&(deviceOutput||interpolate)&&
                    ((realtime&&!direction.publishedBodies().empty()) ||
                     direction.needsHost(sequence,tick,rate) ||
                     (interpolate&&direction.needsHost(sequence,tick+1,rate)));
                if(deviceOutput){
                    if(!publish)output=PhysicsOutput::AdvanceOnly;
                    else if(!targets)output=PhysicsOutput::DeviceOnly;
                }
                if(!lanes.empty()){
                    drives.clear();
                    const float speed=float((local-sequence.animation(start))*rate);
                    for(auto& lane:lanes)lane.append(at,local,speed,drives);
                }
                if(cfg.enableJointReports){
                    reactions.clear();
                    if(cfg.enableHand){
                        if(log.traceJoints()||sequence.support.reaction==Response::HandDrive)
                            reactions.push_back({JointSource::HandDrive});
                        if(log.traceJoints()||sequence.support.reaction==Response::Grip)
                            reactions.push_back({JointSource::Grip});
                    }
                    if(log.traceJoints()||sequence.support.reaction==Response::BodyDrives)
                        for(const auto& drive:drives)
                            if(log.traceJoints()||sequence.support.driven(drive.id))
                                reactions.push_back({JointSource::BodyDrive,drive.id});
                }
                PhysicsInput command{.target=input.position,.grip=input.grip,.loads=loads,.output=output,
                                     .drives=drives,.reactions=reactions,
                                     .posesOnly=deviceOutput&&output==PhysicsOutput::Interactive};
                const auto result=stream->step(command,{},interpolate&&historyCut);
                // Additional consumers must declare their read sets before the pool is created.
                ensure(!result.blocked(),"Simulation writer contention or undeclared reader");
                state=result.state;
                ensure(state.tick==tick,"Rejected fixed-step physics input");
                if(log.traceJoints())log.fixed(epoch,at,local,state,drives,reactions);
                m.hostSamples+=state.output==PhysicsOutput::Interactive;
                m.deviceOnly+=state.output==PhysicsOutput::DeviceOnly;
                m.advanceOnly+=state.output==PhysicsOutput::AdvanceOnly;
                if(m.costs)m.costs->record(solver->lastPublish(),result.slot,state);
            }
            signals.observe(state,epoch,tick,at,input.source,true,input.cancelled);
            if(sequence.support.enabled)motion.advance(start,at,sequence.support,fixedEval.pose,*actor,graph,state,solver,drives,reactions,signals,epoch,tick);
            feedback.pulse*=std::exp(-cfg.fixedDt*6.f);
            if(state.contacts.sampled)program.react(state,feedback);
            if(at+1.e-9<seek)feedback.capture=false;
            if(cfg.enableHand)contact.advance(state,cfg,solver);
            if(replay){
                visit(observation,at);
                replay->pending.completed(observation,replay->current);
            }
            totals.observe(state);
            moved=true;++m.simSteps;
        }
        if(stream){
            read=stream->latest();
            ensure(read && read->state.tick==tick,"Missing final physics publication");
            raw=resources::publication(read).version;
            state=read->state;
            if(m.costs)m.costs->simulation.record(*read,stream->stats(),!moved,(t-double(tick)/rate)*1000.);
            // Repeated presentations borrow the existing storage without a
            // producer call, a GPU copy or a replay of the previous metrics.
            if(!moved&&m.costs){
                const PhysicsPublishMetrics reused{.path=PhysicsPublishPath::Reuse,.generation=state.generation,
                    .tick=tick,.slot=read->slot,.sourceSlot=read->slot};
                m.costs->record(reused,read->slot,state,false);
            }
        }
        if(solver&&log.traceBodies())log.published(epoch,m.frame,double(tick)/rate,state,cfg,*solver);

        if(!replay)visit(inputs,t);
        m.physics=millis(before);
    }
};

inline void describeSimulation(Measure& m,uint64_t epoch,const FixedPublication& shown,
                               const PhysicsState& state,const PhysicsConfig& cfg,double rate,bool active){
    stampSimulation(m,epoch,shown.tick);
    m.bodyId=state.grabbedId;
    m.simulationSeconds=double(shown.tick)/rate;
    const auto& b=shown.motion.output;
    m.balance=b.pelvisOffset;
    m.tilt=b.torsoRotation;
    m.stepFoot=b.leftFootOffset+b.rightFootOffset;
    m.stepPhase=b.stepPhase;
    m.balanceMargin=b.balanceMargin;
    m.handEnabled=cfg.enableHand;
    m.propEnabled=cfg.enableProp;
    m.hand=cfg.enableHand?state.hand.position:glm::vec3(0);
    m.prop=cfg.enableProp?state.prop.position:glm::vec3(0);
    m.contactSampled=active&&state.contacts.sampled;
    m.valid=state.contacts.sampled?int(state.contacts.valid):-1;
    m.contact=state.contacts.handTable;
    m.grab=state.grabbed;
}
} // namespace studio
