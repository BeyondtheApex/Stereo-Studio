#include "bridge/Solver.hpp"
#include "bridge/PhysicsDevice.hpp"
#include "../physics/Download.hpp"
#include <glm/geometric.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <stdexcept>
#if defined(_WIN32) && defined(STUDIO_SOLVER_MODULE)
#include <windows.h>
#endif

namespace {
using namespace studio;
using namespace studio::bridge;

template<class F>void reject(F&& f){
    try{f();}catch(const std::exception&){return;}
    throw std::runtime_error("Invalid solver binding succeeded");
}
template<class T> T decode(std::span<const std::byte> bytes){
    ensure(bytes.size()==sizeof(T),"Unexpected proof width");
    T value;
    std::memcpy(&value,bytes.data(),bytes.size());
    return value;
}
struct Pose {glm::vec4 rotation;glm::vec3 position;float valid;};
struct Proof {Pose pose;SolverFeedback feedback;};
static_assert(sizeof(Proof)==64);

void run(Device& d,const std::filesystem::path& root){
    runtime::Host world;
    auto file=root/"SolverWorld.ir.json";
    world.load(file);
    render::Session session(d,root/"Solver.ir.json");
    const auto audit=session.unit("audit"),preview=session.unit("preview");
    const auto poses=session.source("audit/poses"),feedback=session.source("audit/feedback");
    const auto display=session.source("preview/poses");
    const auto& plan=session.plan(audit);
    auto owner=world.entity("rig","wrist");
    auto key=world.column("solverFeedback","solver-reactions-v1",32,4);
    const std::array joints{SolverJoint{owner}};
    PhysicsProvider provider;
    PhysicsConfig config;
    {
        SolverSource posesOnly(d,provider.acquire(physicsDevice(d)),config);
        reject([&]{posesOnly.bindFeedback(plan,world,joints);});
        reject([&]{(void)posesOnly.sample(poses,{},{.fluid=SolverSurface{feedback,414}});});
        ensure(posesOnly.advance({.target=config.handStart}).status==PhysicsCommitStatus::Published&&
               posesOnly.sample(display).has_value()&&!posesOnly.costs().sampleNs&&
               !posesOnly.stream().solver().metrics().jointBatches,"Pose-only source consumed joint or timing work");
    }
    config.enableJointReports=true;
    config.enableProfiling=true;
    SolverSource source(d,provider.acquire(physicsDevice(d)),config,{.singleReaders=4});
    reject([&]{(void)source.sample(poses,feedback);});
    reject([&]{source.bindFeedback(plan,world,std::array{joints[0],joints[0]});});
    auto stale=world.create("rig","stale");
    ensure(world.destroy(stale),"Failed to release a test owner");
    reject([&]{source.bindFeedback(plan,world,std::array{joints[0],SolverJoint{stale}});});
    reject([&]{source.bindFeedback(plan,world,std::array{SolverJoint{owner,JointSource::BodyDrive}});});
    source.bindFeedback(plan,world,joints,2);
    reject([&]{source.bindFeedback(plan,world,joints);});

    PhysicsInput input{.target=config.handStart};
    auto advance=[&](uint64_t tick){
        input.target.x=config.handStart.x+.1f*std::sin(float(tick)*.1f);
        input.effectiveTick=tick;
        auto result=source.advance(input,tick>8);
        ensure(result.status==PhysicsCommitStatus::Published&&result.state.tick==tick,"Step not published");
        world.step();
        ensure(world.version().sequence==tick,"Runtime clock and solver drifted");
        return result;
    };
    auto proof=[&](render::Unit unit){
        auto& result=session.decision(unit);
        ensure(result.receipt.has_value(),"Solver input missing");
        return session.read(unit,*result.receipt,session.plan(unit).output("proof")).value();
    };
    auto wait=[&]{
        STUDIO_VK(d.wait(d.submittedPoint(),10'000'000'000ull));
        session.poll();
    };
    for(uint64_t i=1;i<=8;++i){
        auto step=advance(i);
        auto frame=source.sample(display).value();
        ensure(frame.count==1&&frame.tick==i&&frame.sample.sequence==step.sequence,"Wrong pose-only sample");
        session.advance({frame.sample,frame.values()});
        wait();
        ensure(session.decision(audit).state==render::Delivery::Missing,"Absent feedback silently substituted");
        ensure(glm::distance(decode<Pose>(proof(preview)).position,step.state.hand.position)<1e-5f,
               "Hand position did not come from the live solver");
    }
    reject([&]{(void)source.sample(poses,feedback);});
    auto start=source.costs();
    ensure(start.steps==8&&start.bindings==8&&!start.feedbackQueries&&!start.transfer.pages&&
           !start.transfer.uploadedBytes&&!start.surfaceBindings&&!start.surfaceBytes&&world.records(key).data.empty()&&
           !source.stream().solver().metrics().jointBatches,"Unused solver consumer caused work");

    reject([&]{source.reserveFeedback(3);});
    source.reserveFeedback();
    source.reserveFeedback();
    auto prepared=source.costs();
    ensure(prepared.transfer.pages==1&&!prepared.transfer.uploadedBytes&&!prepared.feedbackQueries&&
           !prepared.transfer.publications,"Preparation published data or consumed a page twice");
    float peak=0;
    for(uint64_t i=9;i<=40;++i){
        auto step=advance(i);
        if(i==11){
            auto wrong=input;
            wrong.effectiveTick=99;
            ensure(source.advance(wrong,true).status==PhysicsCommitStatus::Rejected,
                   "Wrong solver command was accepted");
        }
        auto frame=source.sample(poses,feedback).value();
        auto other=source.sample(display).value();
        auto repeated=source.sample(poses,feedback).value();
        auto& a=frame.ports[0].input;
        auto& b=other.ports[0].input;
        ensure(a.lease&&a.lease==b.lease&&a.view.handle==b.view.handle&&a.producer.version==step.sequence&&
               a.producer.generation==step.state.generation&&a.producer.origin==frame.sample.origin&&
               frame.sample==other.sample&&frame.sample==repeated.sample&&frame.tick==i&&
               std::abs(frame.sample.seconds-double(config.fixedDt)*i)<1e-10&&
               frame.ports[1].input.lease==repeated.ports[1].input.lease,"Different publication for same tick");
        auto read=source.stream().latest();
        ensure(read->buffers[PhysicsSample::Pose].buffer==a.view.handle&&a.view.bytes==112&&
               a.producer.ready.timeline==read->ready.timeline&&a.producer.ready.value==read->ready.value,
               "Pose copied or completion lost");
        const std::array values{frame.ports[0],frame.ports[1],other.ports[0]};
        session.advance({frame.sample,values});
        wait();
        auto& selected=session.decision(preview).inputs[0];
        ensure(selected.generation==a.producer.generation&&selected.source==a.producer.origin&&
               selected.version==a.producer.version,"Lost solver generation on selection");
        auto full=decode<Proof>(proof(audit));
        auto hand=decode<Pose>(proof(preview));
        ensure(!std::memcmp(&full.pose,&hand,sizeof(hand))&&hand.valid==1&&
               glm::distance(hand.position,step.state.hand.position)<1e-5f&&
               glm::distance(hand.rotation,step.state.hand.rotation)<1e-5f,"GPU pose mismatch");
        auto records=world.records(key);
        auto& joint=full.feedback;
        ensure(records.data.size()==sizeof(joint)&&!std::memcmp(records.data.data(),&joint,sizeof(joint))&&
               world.owners(key).front()==owner&&joint.generation==step.state.generation&&joint.tick==i&&
               joint.observed==1,"Joint feedback did not match ECS or solver clock");
        std::array<JointReaction,1> check{};
        ensure(source.stream().solver().readReactions(check,step.state.generation)&&
               glm::length(check[0].force)==joint.forceN&&glm::length(check[0].torque)==joint.torqueNm,
               "Rendered force is not the measured D6 reaction");
        peak=std::max(peak,joint.forceN);
    }
    auto result=source.costs();
    auto metrics=source.stream().solver().metrics();
    auto& t=result.transfer;
    ensure(result.sampleNs&&result.feedbackNs<=result.sampleNs&&result.maxSampleNs<=result.sampleNs&&
           result.steps==40&&result.leases==40&&result.bindings==104&&result.boundBytes==104*112&&result.feedbackQueries==32&&
           result.feedbackRows==32&&t.hits==32&&t.publications==32&&t.ranges==32&&
           t.uploadedBytes==t.pages*128+(32-t.pages)*32&&t.uploadedBytes<32*128&&
           metrics.jointBatches==32&&metrics.steps==40&&!metrics.bodyReadbacks&&peak>0,"Redundant solver work");
    std::printf("solver steps=%llu bindings=%llu bound=%llu queries=%llu jointBytes=%llu pages=%u "
                "ranges=%llu uploads=%llu compared=%llu peak=%.4f\n",result.steps,result.bindings,
                result.boundBytes,result.feedbackQueries,metrics.jointBytes,t.pages,t.ranges,
                t.uploadedBytes,t.comparedBytes,peak);
    std::printf("leases=%llu reserveNs=%llu sampleNs=%llu feedbackNs=%llu tableNs=%llu maxSampleNs=%llu\n",result.leases,
                result.reserveNs,result.sampleNs,result.feedbackNs,result.tableNs,result.maxSampleNs);
    // Two retained ECS pages must block only feedback. Pose-only sampling
    // still succeeds, and a retry reuses the one query for this solver tick.
    auto one=source.sample(poses,feedback);
    advance(41);
    auto two=source.sample(poses,feedback);
    advance(42);
    ensure(one&&two&&!source.sample(poses,feedback)&&source.sample(display),"Overwrote a retained page");
    one.reset();
    ensure(source.sample(poses,feedback)&&source.costs().feedbackQueries==34&&source.costs().transfer.busy==1,
           "Feedback retry reread joint state");
    world.load(file);
    reject([&]{(void)source.sample(poses,feedback);});
    ensure(source.sample(display).has_value(),"ECS replacement invalidated native pose source");
}

// The validation copy comes from the raw solver views. The public graph must
// observe every lane of both channels with a single lease per generation.
struct OldPublication {
    SolverSurfaceFrame frame;
    DynamicsState shape;
    std::vector<studio_test::P4> snapshot;
};
OldPublication surfaces(Device& d,const std::filesystem::path& root,PhysicsProvider& provider){
    constexpr uint32_t padCount=143,fluidCount=414;
    constexpr uint64_t iterations=16;
    constexpr size_t padBytes=padCount*16,fluidBytes=fluidCount*16;
    runtime::Host world;
    world.load(root/"SolverWorld.ir.json");
    render::Session session(d,root/"Surfaces.ir.json");
    const auto audit=session.unit("surface"),preview=session.unit("liquid");
    const auto poses=session.source("surface/poses"),feedback=session.source("surface/feedback");
    const auto pad=session.source("surface/deformable"),fluid=session.source("surface/fluid");
    const auto other=session.source("liquid/poses"),water=session.source("liquid/fluid");
    const SolverSurfaces both{SolverSurface{pad,padCount},SolverSurface{fluid,fluidCount}};
    const SolverSurfaces liquid{.fluid=SolverSurface{water,fluidCount}};
    const auto device=physicsDevice(d);
    studio_test::Download check(device);
    check.init();
    PhysicsConfig config;
    config.enablePad=config.enableFluid=config.enableJointReports=true;
    SolverSource source(d,provider.acquire(device),config,{.singleReaders=4});
    const std::array joints{SolverJoint{world.entity("rig","wrist")}};
    source.bindFeedback(session.plan(audit),world,joints);
    const auto proof=[&](render::Unit unit){
        auto receipt=session.decision(unit).receipt;
        ensure(receipt.has_value(),"Missing dynamic consumer");
        return session.read(unit,*receipt,session.plan(unit).output("proof")).value();
    };
    std::vector<studio_test::P4> first,expectedFrozen;
    DynamicsState retained{};
    std::optional<SolverSurfaceFrame> frozen;
    for(uint64_t tick=1;tick<=iterations;++tick){
        const bool full=tick>4;
        world.step();
        auto command=PhysicsInput{.target=config.handStart,.effectiveTick=tick};
        command.target.x+=.025f*std::sin(float(tick));
        auto step=source.advance(command,full);
        ensure(step.status==PhysicsCommitStatus::Published,"Dynamic solver failed to publish");
        const auto read=source.stream().latest();
        if(tick==1){
            reject([&]{(void)source.sample(poses,{},{});});
            auto invalid=both;
            --invalid.deformable->count;
            reject([&]{(void)source.sample(poses,{},invalid);});
            invalid=both;
            invalid.fluid->source=pad;
            reject([&]{(void)source.sample(poses,{},invalid);});
            invalid=both;
            ++invalid.fluid->source.owner;
            reject([&]{(void)source.sample(poses,{},invalid);});
            ensure(!source.costs().bindings&&!source.costs().leases,"Rejected surface retained a reader");
        }
        auto flow=source.sample(other,{},liquid).value();
        ensure(flow.count==2&&flow.tick==tick&&flow.topology==read->state.topology&&
               !flow.deformableCount&&flow.fluidCount==fluidCount,"Incorrect liquid publication");
        auto inspect=[&](const render::HostValue& port,PhysicsSample::Buffer channel){
            auto& input=port.input;
            auto& raw=read->buffers[channel];
            ensure(input.lease&&input.lease==flow.ports[0].input.lease&&input.view.handle==raw.buffer&&
                   input.view.offset==raw.offset&&input.view.bytes==raw.bytes&&
                   input.producer.origin==read->world&&input.producer.generation==read->state.generation&&
                   input.producer.version==read->sequence&&input.producer.ready.timeline==read->ready.timeline&&
                   input.producer.ready.value==read->ready.value,"Dynamic publication was copied or retimed");
        };
        inspect(flow.ports[1],PhysicsSample::Fluid);
        if(full){
            auto all=source.sample(poses,feedback,both).value();
            ensure(all.count==4&&all.sample==flow.sample&&all.topology==flow.topology&&
                   all.deformableCount==padCount&&all.fluidCount==fluidCount,"Inconsistent dynamic selection");
            inspect(all.ports[2],PhysicsSample::Pad);
            inspect(all.ports[3],PhysicsSample::Fluid);
            const std::array values{all.ports[0],all.ports[1],all.ports[2],all.ports[3],
                                    flow.ports[0],flow.ports[1]};
            session.advance({all.sample,values});
            if(!frozen)frozen=std::move(all);
        }else{
            session.advance({flow.sample,flow.values()});
            ensure(session.decision(audit).state==render::Delivery::Missing&&
                   !source.costs().feedbackQueries&&!source.costs().transfer.pages,
                   "No joint consumer requested work");
        }
        STUDIO_VK(d.wait(d.submittedPoint(),10'000'000'000ull));
        session.poll();
        const auto raw=check.get(read->state.dynamics);
        ensure(raw.size()==padCount+fluidCount,"Unexpected validation range");
        if(tick==1)first=raw;
        if(tick==5){
            retained=read->state.dynamics;
            expectedFrozen=raw;
        }
        if(tick==iterations){
            ensure(std::memcmp(first.data(),raw.data(),padBytes)!=0&&
                   std::memcmp(first.data()+padCount,raw.data()+padCount,fluidBytes)!=0,
                   "Dynamic reference never changed");
        }
        const auto small=proof(preview);
        ensure(small.size()==sizeof(Pose)+fluidBytes&&
               !std::memcmp(small.data()+sizeof(Pose),raw.data()+padCount,fluidBytes),
               "Liquid preview did not match raw PBD records");
        if(full){
            const auto data=proof(audit);
            ensure(data.size()==sizeof(Proof)+padBytes+fluidBytes&&
                   !std::memcmp(data.data()+sizeof(Proof),raw.data(),padBytes+fluidBytes)&&
                   !std::memcmp(data.data(),small.data(),sizeof(Pose))&&
                   decode<Proof>(data.first(sizeof(Proof))).feedback.tick==tick,
                   "Published surfaces or feedback differ from the same-tick solver");
        }
    }
    // The graph and the caller's transient PhysicsRead have long since
    // retired. Only the held frame keeps these original buffers immutable.
    auto delayed=check.get(retained);
    ensure(delayed.size()==expectedFrozen.size()&&
           !std::memcmp(delayed.data(),expectedFrozen.data(),padBytes+fluidBytes),
           "A held dynamic lease was recycled after a later submission");
    auto totals=source.costs();
    ensure(frozen&&frozen->tick==5&&totals.steps==iterations&&totals.leases==iterations&&
           totals.feedbackQueries==iterations-4&&totals.surfaceBindings==iterations+2*(iterations-4)&&
           totals.surfaceBytes==iterations*fluidBytes+(iterations-4)*(padBytes+fluidBytes),
           "Unexpected dynamic binding or lease work");
    std::printf("surfaces ticks=%llu pad=%u fluid=%u views=%llu bytes=%llu leases=%llu feedback=%llu\n",
                iterations,padCount,fluidCount,totals.surfaceBindings,totals.surfaceBytes,totals.leases,
                totals.feedbackQueries);
    return {std::move(*frozen),retained,std::move(expectedFrozen)};
}

// The session, ECS, and producer are gone. The joint table owns an
// independent page. The last particle view alone must keep the old
// solver world available until its caller explicitly returns the lease.
void replace(Device& d,const std::filesystem::path& root){
    auto module=[](bool expected){
#if defined(_WIN32) && defined(STUDIO_SOLVER_MODULE)
        ensure((GetModuleHandleW(L"studio_physx.dll")!=nullptr)==expected,
               "Solver registration lifetime differs from its last device reader");
#else
        (void)expected;
#endif
    };
    const auto device=physicsDevice(d);
    PhysicsProvider active;
    module(false);
    auto old=surfaces(d,root,active);
    module(true);
    auto& ports=old.frame.ports;
    auto& particle=ports[3].input.lease;
    std::weak_ptr<const void> last=particle;
    ensure(ports[1].input.lease&&ports[1].input.lease!=particle,"Joint page aliases a solver read");
    ports[0].input.lease.reset();
    ports[2].input.lease.reset();
    ensure(particle.use_count()==1&&!last.expired(),"Unexpected outstanding dynamic readers");
    PhysicsProvider next=active;
    {
        PhysicsConfig config;
        SolverSource candidate(d,next.acquire(device),config);
        ensure(candidate.advance({.target=config.handStart,.effectiveTick=1}).status==PhysicsCommitStatus::Published,
               "Candidate failed with an outstanding old particle read");
        auto sample=candidate.stream().latest();
        ensure(sample&&sample->world!=ports[3].input.producer.origin,"Replacement reused the old world");
    }
    module(true);
    studio_test::Download check(device);
    check.init();
    auto bytes=check.get(old.shape);
    ensure(bytes.size()==old.snapshot.size()&&
           !std::memcmp(bytes.data(),old.snapshot.data(),bytes.size()*sizeof(studio_test::P4)),
           "Old surfaces changed during solver replacement");
    particle.reset();
    ensure(last.expired()&&ports[1].input.lease,"Leaked the final reader or lost the independent ECS page");
    module(false);
    {
        PhysicsProvider reopened;
        SolverSource fresh(d,reopened.acquire(device),PhysicsConfig{});
        module(true);
    }
    module(false);
    std::printf("solver_replaced old_tick=%llu old_vertices=%zu final_reader=returned independent_page=1 reopened=1\n",
                old.frame.tick,bytes.size());
}
}
int main(int argc,char** argv)try{
    studio::ensure(argc==2,"Expected test plans");
    studio::Device d;
    d.init({},true,UINT32_MAX,14);
    run(d,argv[1]);
    replace(d,argv[1]);
    d.destroy();
    studio::ensure(!d.validationWarnings&&!d.validationErrors,"Vulkan diagnostics in solver bridge");
    return 0;
}catch(const std::exception& e){
    std::fprintf(stderr,"%s\n",e.what());
    return 1;
}
