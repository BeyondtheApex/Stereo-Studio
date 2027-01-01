#include "bridge/PhysicsDevice.hpp"
#include "physics/SimulationStream.hpp"
#include <array>
#include <cmath>
#include <cstdio>
#include <stdexcept>

namespace {
using namespace studio;

void run(const PhysicsSdk& sdk,const PhysicsDevice& device,PhysicsBackend backend){
    PhysicsConfig config;
    config.backend=backend;
    config.enableHand=false;
    config.enableTable=false;
    config.bodies={
        SceneBody{.id=17,.position={-.27f,.925f,.32f},.halfExtents={.4f,.065f,.3f}},
        SceneBody{.id=18,.shape=BodyShape::Sphere,.position={.75f,.4f,.42f},.radius=.04f},
        SceneBody{.id=19,.position={.68f,1.6f,.42f},.mass=.1f}};
    SimulationStream world(sdk,device,config,{.singleReaders=4,.keepPrevious=true});
    PhysicsReceipt receipt{};
    PhysicsInput command{.target=config.handStart,.receipt=&receipt};
    const auto generation=world.latest()->state.generation;
    uint64_t tick=0,topology=1;
    auto step=[&](bool accept){
        command.effectiveTick=tick+1;
        auto result=world.step(command);
        ensure(receipt.receivedNs&&receipt.feedbackNs>=receipt.receivedNs&&
               receipt.requestedTick==tick+1&&receipt.generation==command.generation,
               "Command ingress or requested clock was lost");
        if(accept){
            ++tick;
            if(!command.colliders.empty())++topology;
            ensure(result.status==PhysicsCommitStatus::Published&&result.state.tick==tick&&
                   result.state.generation==generation&&result.state.topology==topology&&
                   receipt.appliedTick==tick&&receipt.appliedNs>=receipt.receivedNs&&
                   receipt.appliedNs<=receipt.feedbackNs,"Missing application time or duplicate step");
        }else{
            ensure(result.status==PhysicsCommitStatus::Rejected&&!receipt.appliedTick&&!receipt.appliedNs,
                   "Rejected collider edit retained an application time");
        }
        auto sample=world.latest();
        ensure(receipt.feedbackTick==tick&&receipt.topology==topology&&sample->state.tick==tick&&
               sample->state.topology==topology&&sample->state.generation==generation,
               "Invalid feedback clock or topology");
    };
    command.generation=generation;
    command.topology=topology;
    const ColliderSize platform{17,BodyShape::Box,{.4f,.015f,.3f}};
    const ColliderSize sphere{18,BodyShape::Sphere,{},.065f};
    std::array updates{platform,sphere};
    command.colliders=updates;
    command.generation=generation+1;
    step(false);
    command.generation=generation;
    updates[1]=platform;
    step(false);
    updates[1]=ColliderSize{19,BodyShape::Box,{.03f,.03f,.03f}};
    step(false);
    updates[1]=ColliderSize{18,BodyShape::Sphere,{},-.1f};
    step(false);
    updates[1]=ColliderSize{18,BodyShape::Box,{.1f,.1f,.1f}};
    step(false);
    updates[1]=sphere;
    const std::array missing{BodyLoad{999}};
    command.loads=missing;
    step(false);
    command.loads={};
    command.colliders={};
    for(int i=0;i<60;++i)step(true);
    {
        auto before=world.latest();
        const auto rest=before->state.prop.position.y;
        ensure(std::abs(rest-1.055f)<.005f,"Partial collider edit escaped rejection");
        command.colliders=updates;
        step(true);
        auto after=world.latest();
        ensure(!before.canBlendTo(after)&&before->state.topology==1&&after->state.topology==2,
               "Presentation interpolated incompatible collider topologies");
        command.colliders={};
        step(false); // Old revision cannot issue commands to the resized scene.
        command.topology=topology;
        step(true);
        ensure(after.canBlendTo(world.latest()),"Compatible publications stopped interpolating");
        ensure(world.reset(config)==PhysicsCommitStatus::ReaderPressure,
               "Reset discarded an active owner");
    }
    for(int i=0;i<110;++i)step(true);
    const auto final=world.latest()->state.prop.position.y;
    const auto stats=world.solver().metrics();
    ensure(std::abs(final-1.005f)<.006f&&stats.steps==tick&&stats.rejectedCommands==7&&
           stats.inputBytes>=sizeof(updates)&&!stats.errors&&!stats.warnings,
           "Resized geometry did not change the real collision response");
    ensure(world.reset(config)==PhysicsCommitStatus::Published&&world.latest()->state.generation!=generation&&
           world.latest()->state.topology==1,"Reset preserved a stale collider revision");
    std::printf("colliders mode=%s ticks=%llu rejected=%llu topology=%llu settled=%.6f\n",
                backend==PhysicsBackend::Cpu?"CPU":"Direct",tick,stats.rejectedCommands,topology,final);
}
}
int main()try{
    studio::PhysicsSdk sdk;
    run(sdk,{},studio::PhysicsBackend::Cpu);
    studio::Device d;
    d.init({},true,UINT32_MAX,14);
    run(sdk,studio::bridge::physicsDevice(d),studio::PhysicsBackend::VulkanDirect);
    d.destroy();
    studio::ensure(!d.validationWarnings&&!d.validationErrors,"Vulkan diagnostics in collider test");
    return 0;
}catch(const std::exception& e){
    std::fprintf(stderr,"%s\n",e.what());
    return 1;
}
