#include "Stream.hpp"
#include "bridge/PhysicsDevice.hpp"
#include "bridge/PhysicsLayout.hpp"
#include "bridge/Solver.hpp"
#include "runtime/ForceWindows.hpp"
#include <algorithm>
#include <set>

namespace studio::host::bindings {
namespace {
struct Surface {
    size_t slot;
    uint32_t count;
};
struct Feedback {
    size_t slot;
    render::Plan plan;
    std::string port;
    std::vector<wire::RendererReaction> rows;
    std::vector<bridge::SolverJoint> joints;
    uint32_t capacity;
    Feedback(Registry& r,wire::RendererFeedback spec)
        :slot(r.slot(spec.unit,spec.port)),plan(r.plan(spec.unit)),port(std::move(spec.port)),
         rows(std::move(spec.rows)),capacity(render::Table::recordCapacity(plan,port,sizeof(bridge::SolverFeedback),{})){
        ensure(!rows.empty()&&rows.size()<=capacity,"Wrong solver feedback capacity");
    }
    void resolve(runtime::Host& runtime,const World& world){
        auto column=runtime.column("solverFeedback","solver-reactions-v1",sizeof(bridge::SolverFeedback),capacity);
        ensure(runtime.records(column).data.empty(),"Expected empty solverFeedback column");
        std::set<uint64_t> owners;
        std::set<std::string> bodies;
        joints.reserve(rows.size());
        for(const auto& row:rows){
            auto owner=runtime.entity(row.space,row.owner);
            ensure(runtime.alive(owner),"Unknown solver feedback owner "+row.owner);
            ensure(owners.insert(owner.key).second&&bodies.insert(row.body).second,
                   "Duplicate solver feedback owner or drive");
            if(row.body=="$hand"){
                ensure(world.physics.enableHand,"Unknown solver feedback drive "+row.body);
                joints.push_back({owner,JointSource::HandDrive});
            }else{
                auto drive=std::ranges::find_if(world.drives,[&](const DriveLane& lane){
                    return lane.id<world.names.size()&&world.names[lane.id]==row.body;
                });
                ensure(drive!=world.drives.end(),"Unknown solver feedback drive "+row.body);
                joints.push_back({owner,JointSource::BodyDrive,drive->id});
            }
        }
        rows.clear();
    }
};
class Simulation final:public Stream {
    size_t slot;
    uint32_t hz;
    double duration;
    std::shared_ptr<const World> world;
    std::shared_ptr<PhysicsProvider> provider;
    RuntimeReader runtime;
    std::unique_ptr<Feedback> feedback;
    std::optional<Surface> deformable,fluid;
    std::optional<bridge::SolverSource> solver;
    size_t windows{};
    std::vector<size_t> active;
    std::vector<BodyLoad> loads;
    std::vector<BodyDrive> drives;
    uint64_t tick{};
public:
    Simulation(Registry& r,std::shared_ptr<PhysicsProvider> domain,wire::RendererPhysics spec,RuntimeReader rows)
        :slot(r.slot(spec.unit,spec.port)),hz(spec.fixedHz),duration(spec.duration),
         world(World::compile(std::move(spec.world),duration,duration)),
         provider(std::move(domain)),runtime(std::move(rows)){
        const auto& plan=r.plan(spec.unit);
        const auto& data=plan.description().resources.at(plan.input(spec.port));
        const auto& config=world->physics;
        ensure(world->simulate()&&!world->pressure,"Expected a physics world without character pressure");
        const auto dynamic=std::ranges::count_if(config.bodies,[](auto& b){return b.mass>0;});
        constexpr auto layout=bridge::physicsLayout(PhysicsSample::Pose);
        ensure(data.format==wire::RenderFormat::Buffer&&data.width==layout.firstByte+dynamic*layout.strideBytes,
               "Wrong solver pose port "+spec.port);
        auto surface=[&](const wire::RendererSurface& input,PhysicsSample::Buffer channel,bool enabled){
            ensure(enabled,"Inactive solver surface "+input.port);
            const auto& target=r.plan(input.unit);
            const auto& buffer=target.description().resources.at(target.input(input.port));
            const auto stride=bridge::physicsLayout(channel).strideBytes;
            ensure(input.count&&buffer.format==wire::RenderFormat::Buffer&&buffer.width==uint64_t(input.count)*stride,
                   "Wrong solver surface port "+input.port);
            return Surface{r.slot(input.unit,input.port),input.count};
        };
        if(spec.deformable)deformable=surface(*spec.deformable,PhysicsSample::Pad,config.enablePad);
        if(spec.fluid)fluid=surface(*spec.fluid,PhysicsSample::Fluid,config.enableFluid);
        if(spec.feedback){
            ensure(runtime!=nullptr,"Solver feedback requires a Runtime");
            feedback=std::make_unique<Feedback>(r,std::move(*spec.feedback));
            if(!r.schedule.background)feedback->resolve(runtime->host(),*world);
        }
        active.reserve(world->forces.size());
        loads.reserve(world->forces.size());
        drives.reserve(world->drives.size());
    }
    void activate(Device& d)override{
        auto config=world->physics;
        config.fixedDt=1.f/float(hz);
        if(feedback){
            runtime->activate(d);
            if(feedback->joints.empty())feedback->resolve(runtime->host(),*world);
            config.enableJointReports=true;
        }
        solver.emplace(d,provider->acquire(bridge::physicsDevice(d)),config,PhysicsStreamLimits{.singleReaders=2});
        if(feedback)solver->bindFeedback(feedback->plan,runtime->host(),feedback->joints,3,feedback->port);
    }
    void publish(Frame out,const render::Sample& sample,const StereoView*)override{
        if(runtime)runtime->publish(out,sample,nullptr);
        const auto due=tickAt(sample.seconds,hz);
        while(tick<due){
            const double start=double(tick)/hz;
            const double at=double(++tick)/hz;
            if(!world->forces.empty())sampleForces(world->forces,start,at,hz,windows,active,loads);
            if(!world->drives.empty()){
                drives.clear();
                const double local=std::min(at,duration);
                const float speed=float((local-std::min(start,duration))*hz);
                for(auto& lane:world->drives)lane.append(at,local,speed,drives);
            }
            const bool report=feedback&&tick==due;
            const auto output=world->requireHost||world->physics.enableHand||report?PhysicsOutput::Interactive:
                              tick<due?PhysicsOutput::AdvanceOnly:PhysicsOutput::DeviceOnly;
            const auto step=solver->advance({.target=world->physics.handStart,.loads=loads,.output=output,
                                              .drives=drives,.effectiveTick=tick},report);
            ensure(step.status==PhysicsCommitStatus::Published||
                   (tick<due&&step.status==PhysicsCommitStatus::Advanced),"Solver did not reach the Renderer sample");
        }
        const auto pose=out[slot].source;
        std::optional<render::Source> records;
        if(feedback)records=out[feedback->slot].source;
        auto bind=[&](auto frame){
            const auto count=1u+bool(records)+bool(deformable)+bool(fluid);
            ensure(frame&&frame->tick==tick&&frame->count==count,"Missing solver publication");
            uint32_t next{};
            auto set=[&](size_t target){out[target].input=std::move(frame->ports[next++].input);};
            set(slot);
            if(feedback)set(feedback->slot);
            if(deformable)set(deformable->slot);
            if(fluid)set(fluid->slot);
        };
        if(deformable||fluid){
            bridge::SolverSurfaces extra;
            auto source=[&](Surface s){return bridge::SolverSurface{out[s.slot].source,s.count};};
            if(deformable)extra.deformable=source(*deformable);
            if(fluid)extra.fluid=source(*fluid);
            bind(solver->sample(pose,records,extra));
        }else bind(solver->sample(pose,records));
    }
    void measure(Costs& c)const override{
        auto s=solver->costs();
        c.solves+=s.steps;c.poses+=s.bindings;c.boundBytes+=s.boundBytes;
        c.leases+=s.leases;c.feedback.add(s.transfer);
        c.surfaceBindings+=s.surfaceBindings;c.surfaceBytes+=s.surfaceBytes;
        c.feedbackBatches+=s.feedbackQueries;c.feedbackRows+=s.feedbackRows;
        if(runtime)runtime->measure(c);
    }
};
}
Reader physics(Registry& r,std::shared_ptr<PhysicsProvider> domain,wire::RendererPhysics spec,RuntimeReader rows){
    return std::make_unique<Simulation>(r,std::move(domain),std::move(spec),std::move(rows));
}
} // namespace studio::host::bindings
