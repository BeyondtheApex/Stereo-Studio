#include "physics/SimulationStream.hpp"
#include "PublicationDraw.hpp"
#include "SubmissionGate.hpp"

#include <glm/geometric.hpp>
#include <atomic>
#include <chrono>
#include <future>
#include <string_view>
#include <thread>
#include <type_traits>

using namespace studio_test;

namespace {

using Result=PhysicsCommitStatus;
using Match=PhysicsMatch;
static_assert(!std::is_copy_constructible_v<PhysicsSample>);
static_assert(std::is_same_v<decltype(*std::declval<PhysicsRead>()),const PhysicsSample&>);

PhysicsConfig world(bool dynamics) {
    PhysicsConfig cfg;
    cfg.enableHand=cfg.enableProp=false;
    cfg.enablePad=cfg.enableFluid=dynamics;
    cfg.enableProfiling=true;
    cfg.bodies={{.id=7,.position={-.34f,1.55f,.32f},.mass=.31f},
                {.id=8,.position={-.46f,1.62f,.52f},.mass=.24f}};
    return cfg;
}
constexpr uint32_t named[]={7,8};

void checkDevice(const PhysicsSample& sample,const PhysicsDevice& d) {
    check(sample.compatible(d.device,d.queue,d.family),"same queue rejected");
    check(!sample.compatible(d.device,d.queue,d.family+1),"foreign queue family accepted");
    check(!sample.compatible(d.device,VK_NULL_HANDLE,d.family),"foreign queue accepted");
    check(!sample.compatible(VK_NULL_HANDLE,d.queue,d.family),"foreign device accepted");
    check(sample.owns(sample.state),"sample rejected its own buffer");
    auto impostor=sample.state;
    ++impostor.tick;
    check(!sample.owns(impostor),"foreign tick accepted");
    impostor=sample.state;
    ++impostor.dynamics.pad.range;
    check(!sample.owns(impostor),"foreign range accepted");
    for(const auto& b:sample.buffers)if(b.buffer)
        check(b.bytes && b.stages && b.access && (b.usage&VK_BUFFER_USAGE_STORAGE_BUFFER_BIT) &&
              (b.usage&VK_BUFFER_USAGE_TRANSFER_SRC_BIT),"missing producer range, access or usage");
}

void baseline(const PhysicsDevice& d,Download& io) {
    // A copied handle remains a reference to a mutable publication slot.
    // Retire all device reads before reusing that legacy slot.
    auto cfg=world(false);cfg.frameSlots=1;
    Physics p(d,cfg);
    PhysicsInput in;
    in.output=PhysicsOutput::DeviceOnly;
    const auto old=p.step(in);
    const auto a=io.get(old.gpu);
    for(int i=0;i<8;++i)p.step(in);
    const auto next=p.state();
    const auto b=io.get(next.gpu);
    check(old.gpu.buffer==next.gpu.buffer && old.tick<next.tick && a!=b,
          "legacy alias control did not exercise overwrite");
}

void brackets(const PhysicsDevice& d) {
    auto cfg=world(false);
    cfg.backend=PhysicsBackend::Cpu;
    SimulationStream stream(d,cfg,{.singleReaders=0,.pairReaders=1},named);
    check(stream.stats().slots==5,"pair capacity");
    const auto generation=stream.latest()->state.generation;
    check(stream.bracket({generation,0,.2}).match==Match::NotReady,"future extrapolation");
    check(stream.bracket({generation+1,0,0}).match==Match::WrongGeneration,"generation mismatch");
    PhysicsInput in;
    in.generation=generation;
    in.frameSlot=UINT32_MAX; // ignored by the producer
    const BodyLoad load{7,{3.f,.25f,.5f},{.1f,.2f,.3f}};
    in.loads=std::span(&load,1u);
    const auto first=stream.step(in,named);
    check(first.status==Result::Published && first.state.tick==1 && !first.state.gpu.buffer,
          "producer leaked unowned views");
    {
        auto high=stream.latest();
        auto zero=stream.presentation(high,0.);
        check(zero.match==Match::Between && zero.a.canBlendTo(zero.b),"missed presentation at zero");
        check(!high.canBlendTo(high) && !zero.b.canBlendTo(zero.a),"reversed or identical interval");
        check(zero.bodyPose(7)->position==zero.a->bodyState(7)->position,"low endpoint changed");
        SimulationStream other(stream,cfg,{.keepPrevious=true},named);
        check(other.latest()->world!=high->world && other.presentation(high,.5).match==Match::WrongGeneration &&
              !other.latest().canBlendTo(high),"cross-world interval accepted");
        check(other.step({},named).state.tick==1 && other.step({},named).state.tick==2 &&
              stream.latest()->state.tick==1,"sibling simulation advanced its parent");
    }
    auto pair=stream.bracket({generation,0,.5});
    check(pair.match==Match::Between && pair.a && pair.b,"missing interpolation interval");
    check(!pair.handPose() && !pair.bodyPose(42),"fabricated pose");
    const auto a=pair.a->bodyState(7),b=pair.b->bodyState(7);
    auto pose=pair.bodyPose(7);
    check(a && b && pose && glm::length(pose->position-(a->position+b->position)*.5f)<1.e-6f &&
          std::abs(glm::length(pose->rotation)-1.f)<1.e-5f,"invalid rigid interpolation");
    check(pair.a->buffers[PhysicsSample::Pose].stages==VK_PIPELINE_STAGE_2_HOST_BIT,
          "CPU upload access missing");
    check(stream.bracket({generation,1,0}).match==Match::Exact,"exact boundary");
    check(stream.step(in,named,true).status==Result::Published,"manual cut");
    check(stream.bracket({generation,1,.5}).match==Match::Discontinuous,"crossed explicit cut");
    check(stream.presentation(stream.latest(),0.).match==Match::Discontinuous,"late cut displayed at zero");
    check(stream.presentation(pair.b,.5).match==Match::TooOld,"stale display interval");
    check(stream.bracket({generation,0,0}).match==Match::TooOld,"unretained history accepted");
    for(unsigned i=0;i<12;++i)
        check(stream.step(in,named).status==Result::Published,"capacity omitted active interval");
    check(pair.a->state.tick==0 && pair.b->state.tick==1 &&
          pair.bodyPose(7)->position==pose->position,"pinned interval mutated");
    check(stream.reset(cfg)==Result::ReaderPressure,"reset orphaned a reader");
    pair={};
    check(stream.reset(cfg)==Result::Published,"reset after retiring");
    check(stream.bracket({generation,0,0}).match==Match::WrongGeneration,"old generation readable");
    check(stream.step(in).status==Result::Rejected && stream.latest()->state.tick==0,"stale command");
    bool bad=false;
    try{(void)stream.bracket({generation+1,0,1.});}catch(const std::invalid_argument&){bad=true;}
    check(bad,"noncanonical fraction");
    bad=false;
    try{(void)PhysicsStreamLimits{.pairReaders=UINT32_MAX}.slots();}catch(const std::invalid_argument&){bad=true;}
    check(bad,"slot count overflow");
}

void interactions(const PhysicsDevice& d) {
    PhysicsConfig cfg;
    cfg.handStart=cfg.propStart+glm::vec3{0,.109f,0};
    cfg.enableProfiling=true;
    SimulationStream stream(d,cfg,{.singleReaders=2,.keepPrevious=true});
    auto first=stream.latest();
    const auto generation=first->state.generation;
    PhysicsInput in{cfg.handStart,true};
    const auto held=stream.step(in);
    check(held.status==Result::Published && held.state.justGrabbed && held.state.grabbed,"no grip edge");
    auto grip=stream.latest();
    check(grip->state.grabbed && !grip->state.justGrabbed,"edge visible to readers");
    check(stream.bracket({generation,0,.25}).match==Match::Discontinuous,"blended grip discontinuity");
    const auto stats=stream.solver().metrics();
    for(unsigned i=0;i<12;i++){
        const auto r=stream.publish();
        check(r.status==Result::Reused && !r.state.justGrabbed && r.sequence==held.sequence,
              "duplicate sample advanced state");
    }
    const auto after=stream.solver().metrics();
    check(stats.steps==after.steps && stats.sdkSubmissions==after.sdkSubmissions &&
          stats.bodyReadbacks==after.bodyReadbacks && stream.stats().publications==2,
          "repeated display ran the producer");
    in.grip=false;
    const auto released=stream.step(in);
    check(released.state.justReleased && !stream.latest()->state.justReleased,"no discrete release");
    check(stream.bracket({generation,1,.5}).match==Match::Discontinuous,"blended release");
    check(grip->state.grabbed && !first->state.grabbed,"active lease changed");
    first.reset();grip.reset();
    in.maxContactPairs=0;
    const auto missing=stream.step(in);
    check(!missing.state.contacts.valid && stream.bracket({generation,2,.5}).match==Match::Discontinuous,
          "interpolated invalid contacts");
    check(!stream.solver().metrics().errors,"solver diagnostics");
}

void visual(const PhysicsDevice& d,Download& io,PublicationDraw& draw) {
    auto cfg=world(true);
    SimulationStream stream(d,cfg,{.singleReaders=1,.pairReaders=1});
    PhysicsInput in;
    in.output=PhysicsOutput::DeviceOnly;
    auto visible=stream.step(in);
    check(visible.status==Result::Published && visible.state.output==PhysicsOutput::DeviceOnly,"device fallback");
    check(!visible.state.contacts.sampled && !visible.state.gpu.buffer,"visual commit leaked data");
    auto keep=stream.latest();
    checkDevice(*keep,d);
    check(bool(keep->ready)==d.timelineSemaphore,"Missing or unsupported completion");
    if(keep->ready)vk(keep->ready.wait(d.device,10'000'000'000ull),"mixed completion");
    const auto gen=keep->state.generation;
    const auto pose=io.get(keep->state.gpu);
    const auto points=io.get(keep->state.dynamics);
    draw.verify(keep->state,{});
    const auto before=stream.solver().metrics();
    check(!before.bodyReadbacks,"implicit inspection");
    const auto first=stream.step(in,named);
    const auto second=stream.step(in,named);
    check(first.sequence+1==second.sequence && stream.solver().metrics().bodyReadbacks==4,
          "explicit named reads");
    auto pair=stream.bracket({gen,2,.4});
    check(pair.match==Match::Between && pair.bodyPose(7) && !pair.handPose(),"named interpolation");
    if(d.timelineSemaphore)check(keep->ready.timeline==pair.a->ready.timeline&&
        keep->ready.timeline==pair.b->ready.timeline&&keep->ready.value+1==pair.a->ready.value&&
        pair.a->ready.value+1==pair.b->ready.value,"Completion does not follow publication order");
    const auto saved=stream.stats();
    const auto& view=keep->state;
    check(saved.pinned==3 &&
          saved.pinnedChannels[PhysicsSample::Pose]==3*view.gpu.bytes &&
          saved.pinnedChannels[PhysicsSample::Pad]==3*view.dynamics.pad.range &&
          saved.pinnedChannels[PhysicsSample::Fluid]==3*view.dynamics.fluid.range &&
          saved.pinnedBytes==3*(view.gpu.bytes+view.dynamics.pad.range+view.dynamics.fluid.range),
          "retention did not count every leased publication once");
    for(unsigned i=0;i<10;++i)check(stream.step(in).status==Result::Published,"pair pin exhausted pool");
    check(stream.solver().metrics().bodyReadbacks==4 && !stream.latest()->bodyState(7),
          "reader pulled from current solver");
    check(keep->state.tick==1 && io.get(keep->state.gpu)==pose,"old rigid view overwritten");
    const auto unchanged=io.get(keep->state.dynamics);
    check(unchanged.size()==points.size() &&
          !std::memcmp(unchanged.data(),points.data(),points.size()*sizeof(P4)),"old FEM/PBD view overwritten");
    check(io.get(stream.latest()->state.gpu)!=pose,"solver did not move");
    draw.verify(keep->state,{});
    const auto last=stream.latest()->state.tick;
    in.output=PhysicsOutput::AdvanceOnly;
    check(stream.step(in).status==Result::Advanced && stream.step(in).status==Result::Advanced,"no deferred ticks");
    check(stream.latest()->state.tick==last,"deferred tick exposed");
    const auto done=stream.publish();
    check(done.state.tick==last+2 && done.status==Result::Published,"late materialization");
    check(stream.bracket({gen,last,.125}).match==Match::Gap,"invented missing tick");
    check(stream.publish().status==Result::Reused,"zero step");
    if(d.timelineSemaphore){
        auto current=stream.latest();
        check(current->ready.timeline==keep->ready.timeline&&current->ready.value==keep->ready.value+13,
              "Deferred steps, a slot reuse or a duplicate advanced the timeline");
        vk(current->ready.wait(d.device,10'000'000'000ull),"late materialization");
        vk(keep->ready.query(d.device),"earlier publication completion");
    }
    stream.prepareLoop();
    check(stream.rewindLoop()==Result::ReaderPressure,"rewound with outstanding read");
    pair={};keep.reset();
    check(stream.rewindLoop()==Result::Published && stream.latest()->state.generation==gen+1 &&
          !stream.latest()->state.tick,"standby transition");
    stream.finishLoop();
    check(!stream.solver().metrics().errors,"solver diagnostics");
}

void membership(const PhysicsDevice& d){
    auto cfg=world(false);
    cfg.backend=PhysicsBackend::Cpu;
    const uint32_t reverse[]{8,7},absent[]{42,7};
    SimulationStream stream(d,cfg,{.singleReaders=2},reverse);
    auto before=stream.latest();
    check(before->bodies.size()==2&&before->bodies[0].id==7&&before->bodies[1].id==8,
          "host rows are not ordered by identity");
    check(stream.publish(named).status==Result::Reused,"request order changed membership");
    check(stream.step({},absent).status==Result::Published,"missing optional state");
    auto after=stream.latest();
    check(after->bodies.size()==2&&after->bodies[1].id==42&&!after->bodyState(42)&&
          after->bodyState(7)&&!after->bodyState(8)&&before->bodyState(8),"mixed requested sets");
    check(stream.publish(absent).status==Result::Reused,"explicitly absent row was not reusable");
    bool rejected=false;
    try{(void)stream.publish(reverse);}catch(const std::invalid_argument&){rejected=true;}
    check(rejected&&stream.latest()->sequence==after->sequence&&!stream.stats().failed,
          "rejected reuse mutated an immutable read set");
}

void pressure(const PhysicsDevice& d,Download& io){
    auto stream=std::make_unique<SimulationStream>(d,world(false),PhysicsStreamLimits{.singleReaders=0});
    PhysicsInput in;
    in.output=PhysicsOutput::DeviceOnly;
    auto a=stream->latest();
    const auto first=io.get(a->state.gpu);
    check(stream->step(in).status==Result::Published,"first pin");
    auto copy=a;
    const auto retained=stream->stats();
    check(retained.pinned==1 && retained.pinnedBytes==a->state.gpu.bytes &&
          !retained.pinnedChannels[PhysicsSample::Pad] && !retained.pinnedChannels[PhysicsSample::Fluid],
          "counted duplicate leases as distinct slots");
    a.reset();
    check(stream->step(in).status==Result::ReaderPressure,"failed to defer on pressure");
    check(stream->stats().available==0 && stream->latest()->state.tick==1,"advanced on pressure");
    check(first==io.get(copy->state.gpu),"changed on pressure");
    copy.reset();
    check(!stream->stats().pinnedBytes,"retired publication still counted");
    check(stream->step(in).status==Result::Published,"recovery");
    auto keep=stream->latest();
    auto last=io.get(keep->state.gpu);
    stream.reset();
    check(last==io.get(keep->state.gpu),"lease lost with publisher");
}

// Submit a real read, then deliberately hold its fence unsignalled. The
// producer must reject overwrite even after submission, and resume only
// when the retiring reader releases its lease.
void delayedRead(const PhysicsDevice& d,Download& io){
    SimulationStream stream(d,world(false),{.singleReaders=0});
    PhysicsInput in;
    in.output=PhysicsOutput::DeviceOnly;
    auto lease=stream.latest();
    const auto& pose=lease->state.gpu;
    const auto first=io.get(pose);
    check(stream.step(in).status==Result::Published,"advancing before delayed read");
    io.begin();
    studio::bridge::recordPoseBarrier(io.cmd,pose);
    VkBufferCopy region{0,0,pose.bytes};
    vkCmdCopyBuffer(io.cmd,pose.buffer,io.transfer,1,&region);
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    barrier.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(io.cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,
                         1,&barrier,0,nullptr,0,nullptr);
    vk(vkEndCommandBuffer(io.cmd),"end deferred copy");
    std::future<PhysicsCommit> step;
    SubmissionGate gate(d,io.fence,io.cmd);
    const bool pending=gate.pending();
    step=std::async(std::launch::async,[&]{return stream.step(in);});
    const bool rejected=step.wait_for(std::chrono::seconds(1))==std::future_status::ready;
    gate.open();
    check(pending && rejected && step.get().status==Result::ReaderPressure,"reader did not block overwrite");
    check(!std::memcmp(io.mapped,first.data(),pose.bytes),"delayed reader got later state");
    lease.reset();
    check(stream.step(in).status==Result::Published,"reader did not release after fence");
}

void deviceAdmission(PhysicsDevice d) {
    auto reject=[&](PhysicsDevice invalid,std::string_view expected){
        try{Physics world(invalid,PhysicsConfig{});}
        catch(const std::runtime_error& error){
            check(std::string_view(error.what()).contains(expected),"Wrong device rejection");
            return;
        }
        throw std::runtime_error("Invalid device features accepted");
    };
    auto noOwner=d;
    noOwner.failedSubmissions=nullptr;
    reject(noOwner,"device owner");
    if(d.apiVersion<VK_API_VERSION_1_3){
        d.synchronization2=true;
        reject(d,"synchronization2");
    }
}

void publicationGate(const PhysicsDevice& d,Download& io) {
    auto cfg=world(true);
    cfg.bodies.clear(); // dynamics-only, no binary pose dependency across a host gate
    SimulationStream stream(d,cfg,{.singleReaders=1});
    PhysicsInput in{};
    in.output=PhysicsOutput::AdvanceOnly;
    check(stream.step(in).status==Result::Advanced,"Need an unpublished step");
    std::future<PhysicsCommit> receipt;
    SubmissionGate gate(d,io.fence);
    receipt=std::async(std::launch::async,[&]{return stream.publish();});
    const auto async=receipt.wait_for(std::chrono::seconds(2))==std::future_status::ready;
    auto sample=stream.latest();
    const auto waiting=gate.pending();
    const bool point=sample&&sample->ready&&sample->ready.query(d.device)==VK_NOT_READY&&
                     sample->ready.wait(d.device,0)==VK_TIMEOUT;
    gate.open();
    auto result=receipt.get();
    std::printf("hostAsync=%u pending=%u tick=%llu signal=%u\n",unsigned(async),unsigned(waiting),
                sample?sample->state.tick:0ull,unsigned(point));
    check(async&&waiting&&sample&&sample->state.tick==1&&result.status==Result::Published,
          "Publication blocked on unsolved work");
    check(point,"No observable completion for an in-flight GPU publication");
    vk(sample->ready.wait(d.device,10'000'000'000ull),"observe publication");
    vk(sample->ready.query(d.device),"query completed publication");
    check(stream.publish().status==Result::Reused&&stream.latest()->ready==sample->ready,
          "Duplicate publication signalled a new completion");
    check(!io.get(sample->state.dynamics).empty(),"No dynamics data after completion");
}

void mapped(const PhysicsDevice& d,PhysicsBackend backend){
    auto cfg=world(false);
    cfg.backend=backend;
    cfg.bodies[0].id=31001;
    cfg.bodies[1].id=13;
    cfg.bodies.insert(cfg.bodies.begin()+1,SceneBody{.id=9,.position={-.74f,1.41f,.38f},.mass=0});
    PhysicsRead locked;
    RigidPose original;
    {
        SimulationStream stream(d,cfg,{.singleReaders=2,.pairReaders=1});
        PhysicsInput in{};
        in.posesOnly=true;
        const auto verify=[&](const PhysicsRead& sample){
            check(sample->bodies.empty()&&!sample->bodyState(13),"unrequested full state");
            check(!sample->hasPose(9)&&!sample->hasPose(17),"static or absent body published");
            for(auto id:{13u,31001u}){
                const auto pose=sample->bodyPose(id);
                const auto live=stream.solver().bodyState(id);
                check(pose && live && pose->position==live->position && pose->rotation==live->rotation,
                      "mapped transform disagrees with current solver");
            }
        };
        verify(stream.latest());
        check(stream.step(in).status==Result::Published,"mapped pose step");
        locked=stream.latest();
        verify(locked);
        original=*locked->bodyPose(13);
        check(stream.step(in).status==Result::Published,"mapped pose second step");
        auto upper=stream.latest();
        verify(upper);
        const auto halfway=stream.presentation(upper,.5).bodyPose(13);
        check(halfway && glm::length(halfway->position-.5f*(original.position+upper->bodyPose(13)->position))<1.e-6f,
              "missing or stale mapped interpolation");
        upper.reset();
        for(int i=0;i<14;++i)check(stream.step(in).status==Result::Published,"mapped lease pressure");
        check(stream.latest()->bodyPose(13)->position!=original.position,"motion did not exercise the lease");
        if(backend==PhysicsBackend::VulkanDirect){
            in.posesOnly=false;
            in.output=PhysicsOutput::DeviceOnly;
            check(stream.step(in).status==Result::Published,"device-only step");
            auto hidden=stream.latest();
            check(!hidden->hasPose(13)&&!hidden->bodyPose(31001),"exposed a stale device-only pose");
            check(!stream.solver().metrics().bodyReadbacks,"presentation performed a solver readback");
        }
        check(stream.reset(cfg)==Result::ReaderPressure,"reset released a host-visible slot");
    }
    auto old=locked->bodyPose(13);
    check(old&&old->position==original.position&&old->rotation==original.rotation,
          "host-visible data mutated after world shutdown");
    locked.reset();
}

void sharedSdk(const PhysicsDevice& d,Download& io){
    PhysicsRead retirement;
    {
        PhysicsSdk sdk;
        {
            SimulationStream a(sdk,d,world(false),{.singleReaders=1},named);
            const auto advance=a.step({},named);
            check(advance.status==Result::Published && advance.state.tick==1,"SDK world did not advance");
            retirement=a.latest();
        }
        // There is no live scene owner. New users hold the SDK handle
        // independently of any previous world or its borrowed device.
        const auto bytes=io.get(retirement->state.gpu);
        {
            const auto handle=sdk;
            auto cfg=world(false);
            cfg.backend=PhysicsBackend::Cpu;
            SimulationStream b(handle,d,cfg,{},named);
            check(b.latest()->world!=retirement->world,"world identity reused");
            check(b.step({},named).state.tick==1 && b.step({},named).state.tick==2 &&
                  retirement->state.tick==1,"retired world advanced");
        }
        check(io.get(retirement->state.gpu)==bytes,"reused SDK mutated pinned storage");
    }
    checkDevice(*retirement,d);
    check(!io.get(retirement->state.gpu).empty(),"last reader lost device payload");
    retirement.reset();
    // An independent initialization must not inherit a process singleton.
    SimulationStream fresh(d,world(false),{});
    check(fresh.step({}).state.tick==1,"SDK restart failed");
}

void concurrent(const PhysicsDevice& d){
    SimulationStream stream(d,world(false),{.singleReaders=3});
    PhysicsInput in;
    in.output=PhysicsOutput::DeviceOnly;
    // The writer reserves its destination before requesting the queue.
    // Stall there so the previous committed sample must remain readable.
    const auto initial=stream.stats();
    std::unique_lock gate(*d.queueMutex);
    auto producer=std::async(std::launch::async,[&]{return stream.step(in);});
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(2);
    while(stream.stats().available==initial.available && std::chrono::steady_clock::now()<deadline)
        std::this_thread::yield();
    const bool reserved=stream.stats().available<initial.available;
    const auto old=stream.latest()->state.tick;
    const bool exclusive=reserved && stream.step(in).status==Result::ProducerBusy;
    gate.unlock();
    check(producer.get().status==Result::Published && !old && exclusive,"publication race");
    std::atomic<bool> stop{},bad{};
    std::array<std::jthread,3> readers;
    std::atomic<unsigned> visits{};
    for(auto& r:readers)r=std::jthread([&](std::stop_token token){
        uint64_t seen=0;
        while(!stop && !token.stop_requested()){
            auto sample=stream.latest();
            const auto seq=sample->sequence;
            const auto tick=sample->state.tick;
            auto copy=sample;
            sample.reset();
            std::this_thread::yield();
            if(!seq || seq<seen || seq!=tick+1 || copy->sequence!=seq ||
               copy->state.tick!=tick || copy->slot!=copy->state.gpu.slot)bad=true;
            seen=seq;
            ++visits;
        }
    });
    for(unsigned i=0;i<20;++i)check(stream.step(in).status==Result::Published,"reader budget");
    stop=true;
    for(auto& r:readers)r.join();
    check(!bad && visits && !stream.stats().pinned,"inconsistent concurrent read");
}

} // namespace

int main(int argc,char** argv) try {
    const bool focused=argc==2&&!std::strcmp(argv[1],"--timeline14");
    const bool compatibility=argc==2&&!std::strcmp(argv[1],"--timeline12");
    const bool basic=argc==2&&!std::strcmp(argv[1],"--basic12");
    check(focused||compatibility||basic||argc==1 || (argc==2 && !std::strcmp(argv[1],"--validation")),"invalid option");
    {
        TestDevice device;
        device.init(argc==2,(compatibility||basic)?VK_API_VERSION_1_2:VK_API_VERSION_1_4,!basic,
                    !compatibility&&!basic);
        Download io(device.borrowed);
        io.init();
        PublicationDraw draw(device.borrowed);
        draw.init();
        deviceAdmission(device.borrowed);
        if(!basic)publicationGate(device.borrowed,io);
        visual(device.borrowed,io,draw);
        if(!focused&&!compatibility&&!basic){
            baseline(device.borrowed,io);
            brackets(device.borrowed);
            interactions(device.borrowed);
            membership(device.borrowed);
            pressure(device.borrowed,io);
            delayedRead(device.borrowed,io);
            concurrent(device.borrowed);
            mapped(device.borrowed,PhysicsBackend::Cpu);
            mapped(device.borrowed,PhysicsBackend::VulkanDirect);
            sharedSdk(device.borrowed,io);
        }
    }
    check(!validationErrors && !validationWarnings,"Vulkan diagnostics");
    std::puts("PASS physics stream");
    return 0;
} catch(const std::exception& error) {
    std::fprintf(stderr,"FAIL %s\n",error.what());
    return 1;
}
