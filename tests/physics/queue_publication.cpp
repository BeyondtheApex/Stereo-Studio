#include "physics/SimulationStream.hpp"
#include "physics/PhysicsBuffers.hpp"
#include "Download.hpp"
#include <future>
#include <semaphore>
#include <string_view>
#include "SubmissionGate.hpp"

// Observe the real SDK entry in this executable. Delay the producer on its
// own queue. All signals, consumer waits and data copies run on the device.
namespace probe {
using namespace studio_test;
struct Release;
static Release* active{};
// The test deliberately delays timeline resolution while reusing staging.
// Keep this dependency local to the diagnostic target, never the producer.
void begin(Download& io) {
    io.begin();
    VkBufferMemoryBarrier barrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    barrier.srcAccessMask=barrier.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.srcQueueFamilyIndex=barrier.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
    barrier.buffer=io.transfer;
    barrier.size=VK_WHOLE_SIZE;
    vkCmdPipelineBarrier(io.cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,
                         0,nullptr,1,&barrier,0,nullptr);
}
struct Release {
    Download& blocker;
    std::optional<SubmissionGate> gate;
    VkSemaphore timeline;
    std::binary_semaphore placed{0};
    unsigned calls{},asynchronous{},combined{},invalid{};
    bool reject{},delay{},verify{},disabled{};
    Release(Download& io,VkSemaphore t):blocker(io),timeline(t){active=this;}
    ~Release(){active=nullptr;}
    void arm() {
        begin(blocker);
        vkCmdFillBuffer(blocker.cmd,blocker.transfer,0,4,1);
        vk(vkEndCommandBuffer(blocker.cmd),"end producer gate");
        gate.emplace(blocker.d,blocker.fence,blocker.cmd);
        placed.release();
    }
};
static bool read(physx::PxScene& scene,physx::PxVulkanContext& context,const physx::PxVulkanRigidRead& rr,
                 const physx::PxVulkanSceneReadSubmission& sub) {
    auto send=[&](const auto& s){return physx::PxReadVulkanSceneBatch(scene,context,rr,s);};
    if(active && active->disabled) {
        // This context explicitly declined timeline support. The same
        // physical device supports it and the supplied semaphore is real.
        check(!sub.timeline && !sub.asynchronous,"Disabled feature used");
        auto bad=sub;
        bad.timeline=active->timeline;
        bad.value=2;
        check(!send(bad),"Read used a supported but undeclared feature");
        ++active->invalid;
        return send(sub);
    }
    if(!active || sub.timeline!=active->timeline)return send(sub);
    ++active->calls;
    active->asynchronous+=sub.asynchronous;
    active->combined+=sub.waitCount && sub.joints;
    auto invalid=[&](const auto& bad){
        check(!send(bad),"invalid release accepted");
        ++active->invalid;
    };
    if(active->verify){
        auto bad=sub;
        bad.timeline=VK_NULL_HANDLE;
        invalid(bad);
        bad=sub;
        bad.waits=&sub.timeline;
        bad.waitCount=1;
        invalid(bad);
        bad=sub;
        bad.asynchronous=true;
        invalid(bad);
        if(sub.count) {
            bad=sub;
            bad.prefix=sub.after[0];
            invalid(bad);
        }
        // No rejected request may consume the real binary load wait.
        active->verify=false;
    }
    if(active->reject){
        auto bad=sub;
        bad.value=0;
        return send(bad);
    }
    if(active->delay)active->arm();
    return send(sub);
}
} // namespace probe

#define PxReadVulkanSceneBatch ::probe::read
#include "physics/PhysicsBuffers.cpp"
#undef PxReadVulkanSceneBatch

namespace {
using namespace studio_test;
using Result=PhysicsCommitStatus;

// Copy the complete published ranges on either queue with no host wait
// for readiness. The consuming fence guards the diagnostic readback.
size_t issue(const PhysicsRead& read,Download& io) {
    probe::begin(io);
    VkDeviceSize size=0;
    for(const auto& b:read->buffers)if(b.buffer){
        check(size+b.bytes<=Download::bytes,"staging too small");
        const VkBufferCopy copy{b.offset,size,b.bytes};
        vkCmdCopyBuffer(io.cmd,b.buffer,io.transfer,1,&copy);
        size+=b.bytes;
    }
    check(size!=0,"empty test scene");
    io.submit(read->ready);
    return size_t(size);
}

void compare(const PhysicsRead& read,Download& primary,Download& second) {
    check(read->queue==primary.d.queue && read->queueFamily==primary.d.family,
          "producer identity was replaced");
    const auto n=issue(read,second);
    second.wait();
    check(issue(read,primary)==n,"readback length");
    primary.wait();
    check(!std::memcmp(primary.mapped,second.mapped,n),"different publication on consumer");
    const auto* bytes=static_cast<const std::byte*>(primary.mapped);
    uint32_t status{};
    std::memcpy(&status,bytes+STUDIO_POSE_STATUS,sizeof(status));
    check(!status,"invalid rigid status");
}

void interactive(const PhysicsSdk& sdk,const PhysicsDevice& d,Download& writer,Download& reader) {
    PhysicsConfig cfg;
    cfg.enablePad=cfg.enableFluid=cfg.enableProfiling=cfg.enableJointReports=true;
    SimulationStream split(sdk,d,cfg,{.singleReaders=1});
    auto same=d;
    same.consumer=d.queue;
    SimulationStream control(sdk,same,cfg);
    check(!control.latest()->ready,"same-queue startup release");
    auto initial=split.latest();
    check(initial->ready && initial->ready.value==1,"missing startup release");
    compare(initial,writer,reader);
    const auto first=initial->ready;
    initial.reset();
    probe::Release test(writer,first.timeline);
    PhysicsInput in{.target=cfg.handStart};
    check(control.step(in).status==Result::Published && !control.latest()->ready && !test.calls,
          "same-queue interactive marker");
    test.delay=true;
    auto task=std::async(std::launch::async,[&]{return split.step(in);});
    check(test.placed.try_acquire_for(std::chrono::seconds(3)),"missing read batch");
    const bool blocked=test.gate->pending() && split.latest()->ready==first &&
        task.wait_for(std::chrono::milliseconds(15))==std::future_status::timeout;
    test.gate->open();
    check(task.get().status==Result::Published && test.calls==1,"release not submitted");
    test.delay=false;
    auto keep=split.latest();
    const auto point=keep->ready;
    check(point.timeline==first.timeline && point.value==2,"stale interactive point");
    const auto n=issue(keep,reader);
    reader.wait();
    check(blocked && point.query(d.device)==VK_SUCCESS,"blocking read exposed an unfinished version");
    check(issue(keep,writer)==n,"release byte count");
    writer.wait();
    check(!std::memcmp(writer.mapped,reader.mapped,n),"stale target after release");
    const auto& a=control.solver().lastPublish();
    const auto& b=split.solver().lastPublish();
    check(b.publishSubmissions==1 && b.publishSubmissions==a.publishSubmissions &&
          b.queueSubmissions==a.queueSubmissions && b.solveSubmissions==a.solveSubmissions &&
          b.hostWaits==a.hostWaits && b.hostWaits==1,"duplicate publication submission");
    check(!b.readyValid || ((b.summaryStartTicks-b.beginTicks)&(UINT64_MAX>>(64-b.timestampValidBits)))<=
          ((b.readyTicks-b.beginTicks)&(UINT64_MAX>>(64-b.timestampValidBits))),
          "summary outside the scene batch");
    std::printf("interactive bytes=%zu queue_submits=%u/%u publish_submits=%u/%u blocked=%u\n",
                n,a.queueSubmissions,b.queueSubmissions,a.publishSubmissions,b.publishSubmissions,unsigned(blocked));
    check(split.publish().status==Result::Reused && split.latest()->ready==point && test.calls==1,
          "repeated presentation reissued release");
    JointReaction drive{JointSource::HandDrive};
    BodyLoad load{propBody,{.02f,0,0},{0,0,.0001f}};
    in.loads={&load,1};
    in.reactions={&drive,1};
    test.verify=true;
    for(uint64_t i=0;i<8;++i){
        check(split.step(in).status==Result::Published,"cannot recycle unpinned slots");
        auto read=split.latest();
        check(read->ready.timeline==point.timeline && read->ready.value==i+3,"slot reuse kept an old point");
        check(drive.observed && drive.tick==i+2 && split.solver().lastPublish().publishSubmissions==1,
              "D6, load and cross-queue signal must share the publication");
        compare(read,writer,reader);
    }
    check(test.invalid==4 && test.combined==8 && !test.asynchronous,"incomplete batch validation");
    check(keep->ready==point && test.calls==9 && split.reset(cfg)==Result::ReaderPressure,
          "a pinned consumer lost its publication");
    compare(keep,writer,reader);
    keep.reset();
    const auto published=split.latest()->sequence;
    const auto last=split.latest()->ready;
    in.loads={};
    in.reactions={};
    test.reject=true;
    bool rejected=false;
    try{(void)split.step(in);}
    catch(const std::exception& e){rejected=std::string_view(e.what()).contains("Direct scene publication failed");}
    test.reject=false;
    uint64_t actual{};
    vk(vkGetSemaphoreCounterValue(d.device,last.timeline,&actual),"read retained point");
    check(rejected && split.stats().failed && split.latest()->sequence==published &&
          split.latest()->ready==last && actual==last.value,"rejected batch advanced publication");
    compare(split.latest(),writer,reader);
    check(split.reset(cfg)==Result::Published && split.latest()->ready.value==1,"reset signal");
    compare(split.latest(),writer,reader);
}

void modes(const PhysicsSdk& sdk,const PhysicsDevice& d,Download& writer,Download& reader) {
    PhysicsConfig cfg;
    cfg.enableProp=cfg.enableHand=false;
    cfg.enableProfiling=true;
    cfg.bodies={{.id=55,.position={-.21f,1.24f,.29f},.mass=.1f}};
    SimulationStream stream(sdk,d,cfg);
    auto local=d;
    local.consumer={};
    SimulationStream control(sdk,local,cfg);
    probe::Release test(writer,stream.latest()->ready.timeline);
    // Use the same borrowed VkDevice, without declaring the feature to
    // this solver. Synchronous CPU fallback has one wait and no release.
    {
        auto basic=local;
        basic.timelineSemaphore=false;
        test.disabled=true;
        Physics solver(sdk,basic,cfg);
        PhysicsInput localStep{};
        localStep.output=PhysicsOutput::DeviceOnly;
        const auto state=solver.step(localStep);
        const auto& m=solver.lastPublish();
        uint64_t value{};
        vk(vkGetSemaphoreCounterValue(d.device,test.timeline,&value),"disabled release point");
        check(test.invalid==2 && value==1 && state.output==PhysicsOutput::DeviceOnly &&
              m.publishSubmissions==1 && m.hostWaits==1 && m.waitMs>0 && !m.summarySubmitMs,
              "Incorrect non-timeline fallback");
        test.disabled=false;
    }
    PhysicsInput input;
    input.output=PhysicsOutput::AdvanceOnly;
    check(stream.step(input).status==Result::Advanced && stream.latest()->ready.value==1 && !test.calls,
          "unpublished advance consumed a point");
    test.delay=true;
    auto task=std::async(std::launch::async,[&]{return stream.publish();});
    check(test.placed.try_acquire_for(std::chrono::seconds(3)),"missing asynchronous read");
    const bool early=task.wait_for(std::chrono::seconds(2))==std::future_status::ready;
    if(!early)test.gate->open();
    check(task.get().status==Result::Published && stream.latest()->ready.value==2 && test.calls==1 &&
          test.asynchronous==1 && early,"device publication waited for the producer");
    test.delay=false;
    auto version=stream.latest();
    const auto n=issue(version,reader);
    const auto point=version->ready;
    const bool pending=test.gate->pending() && point.query(d.device)==VK_NOT_READY &&
        point.wait(d.device,0)==VK_TIMEOUT && vkGetFenceStatus(d.device,reader.fence)==VK_NOT_READY;
    test.gate->open();
    reader.wait();
    check(pending && point.query(d.device)==VK_SUCCESS,"consumer did not wait for asynchronous release");
    check(issue(version,writer)==n,"asynchronous byte count");
    writer.wait();
    check(!std::memcmp(writer.mapped,reader.mapped,n),"stale asynchronous data");
    version.reset();
    input.output=PhysicsOutput::DeviceOnly;
    check(stream.step(input).status==Result::Published && stream.latest()->ready.value==3 && test.calls==2 &&
          test.asynchronous==2 && stream.solver().lastPublish().publishSubmissions==1,
          "device-only publication duplicated release");
    check(control.step(input).status==Result::Published &&
          stream.solver().lastPublish().publishSubmissions==control.solver().lastPublish().publishSubmissions,
          "unexpected device-only submission");
    compare(stream.latest(),writer,reader);
    input.output=PhysicsOutput::Interactive;
    input.posesOnly=true;
    check(stream.step(input).status==Result::Published && stream.latest()->ready.value==4 && test.calls==3 &&
          test.asynchronous==2 && stream.solver().lastPublish().publishSubmissions==1 &&
          stream.solver().lastPublish().path==PhysicsPublishPath::BodyPoses,"mapped named release");
    compare(stream.latest(),writer,reader);
    cfg.backend=PhysicsBackend::Cpu;
    SimulationStream cpu(sdk,d,cfg);
    check(cpu.step(input).status==Result::Published && !cpu.latest()->ready && test.calls==3,"pure host marker");
    const auto& view=cpu.latest()->buffers[PhysicsSample::Pose];
    check(view.stages==VK_PIPELINE_STAGE_2_HOST_BIT && view.access==VK_ACCESS_2_HOST_WRITE_BIT,
          "CPU access incorrectly declared");
    compare(cpu.latest(),writer,reader);
    std::printf("peer queue advance=0 device=1 named=1 cpu=0 async_consumer_blocked=1\n");
}

bool run(uint32_t api) {
    TestDevice device;
    device.init(true,api,true,api>=VK_API_VERSION_1_3,false,true);
    const auto& d=device.borrowed;
    if(!d.consumer)return false;
    check(d.consumer!=d.queue,"identical queue handles");
    auto second=d;
    std::mutex queueMutex;
    second.queue=d.consumer;
    second.queueMutex=&queueMutex;
    Download writer(d),reader(second);
    writer.init();reader.init();
    PhysicsSdk sdk;
    auto invalid=d;
    invalid.timelineSemaphore=false;
    bool rejected=false;
    try{SimulationStream bad(sdk,invalid,PhysicsConfig{});}
    catch(const std::exception& e){rejected=std::string_view(e.what()).find("enabled timeline")!=std::string_view::npos;}
    check(rejected,"accepted a distinct queue without an enabled timeline");
    interactive(sdk,d,writer,reader);
    modes(sdk,d,writer,reader);
    return true;
}
} // namespace

int main() try {
    for(auto api:{VK_API_VERSION_1_2,VK_API_VERSION_1_4}){
        if(!run(api)){
            std::puts("SKIP two queues in one device family unavailable");
            return 77;
        }
        studio_test::check(!studio_test::validationErrors && !studio_test::validationWarnings,"validation diagnostics");
    }
    std::puts("PASS cross-queue publication");
    return 0;
} catch(const std::exception& e) {
    std::fprintf(stderr,"FAIL %s\n",e.what());
    return 1;
}
