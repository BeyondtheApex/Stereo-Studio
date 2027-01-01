#include "Download.hpp"

using namespace studio_test;

namespace {

void mixedReset(Physics& world,Download& read) {
    for(unsigned mode:{3u,3u,2u,1u,0u,4u,3u}){
        PhysicsConfig cfg;
        cfg.enablePad=bool(mode&1);
        cfg.enableFluid=bool(mode&2);
        if(mode==4)cfg.backend=PhysicsBackend::Cpu;
        cfg.frameSlots=mode==2?1u:3u;
        cfg.enableProfiling=mode!=1;
        cfg.enableJointReports=true;
        cfg.prewarm=cfg.warmDrives=cfg.warmLoads=mode==3;
        cfg.handStart=cfg.propStart+glm::vec3{0,.109f,0};
        if(mode==3)cfg.bodies={{.id=11,.position={-.50f,1.45f,.52f},.mass=.21f}};

        const auto old=world.state().generation;
        world.reset(cfg);
        const auto& fresh=world.state();
        check(fresh.generation==old+1 && fresh.tick==0 && !fresh.grabbed && fresh.contacts.valid,
              "reset did not start at tick zero");
        check(bool(world.storage())==cfg.enableProfiling,"profiling crossed scenes");
        check(bool(world.bodyState(11))==(mode==3),"old body survived reset");
        check(bool(fresh.dynamics.pad.buffer)==cfg.enablePad &&
              bool(fresh.dynamics.fluid.buffer)==cfg.enableFluid,"old snapshot survived reset");
        if(cfg.enablePad || cfg.enableFluid){
            const auto sample=read.get(fresh.dynamics);
            check(!sample.empty(),"empty device snapshot");
            for(auto v:sample)
                check(std::abs(v.x)<3 && std::abs(v.y)<3 && std::abs(v.z)<3 && std::isfinite(v.w),
                      "invalid device position after reset");
        }
        JointReaction hand{JointSource::HandDrive};
        check(!world.readReactions(std::span(&hand,1),old) && !hand.observed,"stale report");
        PhysicsInput input{cfg.handStart,true};
        input.reactions=std::span(&hand,1);
        const BodyDrive drive{11,{-.45f,1.32f,.52f}};
        const BodyLoad load{11,{.1f,.2f,0.f},{.001f,0.f,0.f}};
        if(mode==3){
            input.drives=std::span(&drive,1);
            input.loads=std::span(&load,1);
        }
        check(world.step(input).justGrabbed && hand.observed && hand.generation==old+1,
              "fresh grip or joint report missing");
        input.grip=false;
        input.drives={};
        input.loads={};
        check(world.step(input).justReleased && hand.tick==2,"fresh release missing");
    }
}

void overlap(Physics& world) {
    PhysicsConfig cfg;
    cfg.enableHand=false;
    cfg.enablePad=cfg.enableFluid=cfg.enableProfiling=true;
    cfg.bodies={{.id=9,.position={-.45f,1.26f,.42f},.mass=.36f}};
    world.reset(cfg);
    check(world.storage() && !world.storage(true),"standby before prepare");
    const auto origin=world.bodyState(9);
    check(origin && std::abs(origin->position.y-1.26f)<.005f,"missing actor");
    world.prepareLoop();
    world.prepareLoop();
    check(world.storage(true).has_value(),"standby unavailable");

    // Deliberately skip any host read of the retired world's final tick.
    // No external renderer submissions exist in this test.
    for(unsigned i=0;i<12;i++){
        const auto old=world.state().generation;
        PhysicsInput input{};
        input.frameSlot=i%3;
        input.generation=old;
        input.output=i%3==0 ? PhysicsOutput::AdvanceOnly : PhysicsOutput::DeviceOnly;
        const auto solved=world.step(input);
        check(solved.tick==1 && solved.output==input.output,"unexpected synchronous fallback");
        if(i%4==2)world.publish((i+1)%3);
        world.rewindLoop();
        check(!world.storage(true),"pending world exposed");
        check(world.state().generation==old+1 && !world.state().tick,"standby generation");
        check(world.step(input).tick==0,"stale input after rewind");
        const auto body=world.bodyState(9);
        check(body && std::abs(body->position.y-origin->position.y)<.00001f,"stale pose");
        const auto storage=world.storage();
        check(storage && storage->sdkDevice && storage->publishDevice,"lost active storage");
    }
    world.finishLoop();
    world.finishLoop();
    check(!world.storage(true),"orphan standby");
    bool rejected=false;
    try {world.rewindLoop();} catch(const std::exception&) {rejected=true;}
    check(rejected,"rewound without prepare");

    world.prepareLoop();
    world.rewindLoop();
    world.reset(cfg);
    check(!world.storage(true) && !world.state().tick,"reset ignored a rebuild");
    const auto before=world.state().generation;
    cfg.frameSlots=0;
    rejected=false;
    try {world.reset(cfg);} catch(const std::exception&) {rejected=true;}
    check(rejected && before==world.state().generation,"invalid input corrupted the scene");
    cfg.frameSlots=1;
    world.reset(cfg);
    check(before+1==world.state().generation && !world.state().tick,"failed recovery");

    // Destruction itself joins the last rebuild.
    world.prepareLoop();
    world.rewindLoop();
}

} // namespace

int main(int argc,char** argv) try {
    check(argc==1 || (argc==2 && !std::strcmp(argv[1],"--validation")),"invalid option");
    {
        TestDevice device;
        device.init(argc==2);
        Download read(device.borrowed);
        read.init();
        Physics world(device.borrowed);
        mixedReset(world,read);
        overlap(world);
        check(!world.metrics().errors && !world.metrics().warnings,"PhysX diagnostics");
    }
    check(!validationErrors && !validationWarnings,"Vulkan diagnostics");
    std::puts("PASS physics lifecycle");
    return 0;
} catch(const std::exception& error) {
    std::fprintf(stderr,"FAIL %s\n",error.what());
    return 1;
}
