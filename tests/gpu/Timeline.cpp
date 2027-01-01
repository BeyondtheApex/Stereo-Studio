// Exercise real submissions with one timeline per owner. A gate is used only
// before batches that cannot wait on any presentation/PhysX binary semaphore.
#include "TestFrame.hpp"
#include "QueueGate.hpp"
#include "gpu/TimestampLayout.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <future>
#include <cstdio>

namespace {
using namespace studio;
using namespace studio::gpu;
using namespace studio::gpu::test;
constexpr uint64_t limit=10'000'000'000;
constexpr auto usage=VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT;

void checkMarker(Resources& pool,ReadTicket ticket,uint32_t marker){
    auto data=pool.read(ticket);
    uint32_t value{};
    ensure(data.size()==sizeof(value),"Incorrect readback size");
    std::memcpy(&value,data.data(),sizeof(value));
    ensure(value==marker,"Completion point exposed the wrong slot");
}
void handovers(Device& d){
    QueueGate a(d),b(d),c(d),e(d);
    auto signal=[](const QueueGate& gate){
        VkSemaphoreSubmitInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
        info.semaphore=gate.handle;info.value=1;info.stageMask=VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        return info;
    };
    a.signal();b.signal();
    auto prior=d.latest();
    auto reject=[&](auto change){
        std::array in{signal(a),signal(b)},out{signal(c),signal(e)};
        QueueBatch batch{.source="invalid-handover",.timelineWaits=in,.timelineSignals=out};
        change(in,out,batch);
        TimelinePoint refused{};
        ensure(d.submit(batch,refused)==VK_ERROR_INITIALIZATION_FAILED&&!refused&&d.latest()==prior,
               "Invalid handover consumed an external signal");
    };
    reject([](auto& in,auto&,auto&){in[1]=in[0];});
    reject([](auto&,auto& out,auto&){out[1]=out[0];});
    reject([](auto& in,auto& out,auto&){out[1]=in[0];});
    reject([](auto& in,auto&,auto& batch){batch.wait=in[0];});
    reject([](auto&,auto& out,auto& batch){batch.signal=out[0];});
    reject([](auto& in,auto&,auto&){in[0].value=0;});
    reject([](auto&,auto& out,auto&){out[0].value=0;});
    reject([](auto& in,auto&,auto&){in[0].stageMask=0;});
    reject([&](auto& in,auto&,auto&){in[0].semaphore=d.submittedPoint().timeline;});
    std::array in{signal(a),signal(b)},out{signal(c),signal(e)};
    QueueBatch batch{.source="paired-handover",.timelineWaits=in,.timelineSignals=out};
    TimelinePoint done{};
    STUDIO_VK(d.submit(batch,done));
    STUDIO_VK(d.wait(done,limit));
    for(const auto& op:out){
        uint64_t value{};
        STUDIO_VK(vkGetSemaphoreCounterValue(d.dev,op.semaphore,&value));
        ensure(value==1,"Lost a return signal");
    }
    ensure(d.latest()==prior+1,"Split a coalesced handover");
}

void transitions(Device& device){
    Resources pool(device,2);
    Frame frame(device);
    const auto resource=pool.buffer(4,usage);
    auto record=[&](uint32_t slot,uint32_t value){
        frame.graph.reset();
        pool.begin(frame.graph,slot);
        auto id=pool.bind(resource);
        pool.fill(id,value);
        auto ticket=pool.readback(id);
        frame.record();
        return ticket;
    };
    TimelinePoint none{};
    const auto start=device.latest();
    ensure(none.query(device.dev)==VK_ERROR_INITIALIZATION_FAILED&&
           none.wait(device.dev,0)==VK_ERROR_INITIALIZATION_FAILED,"Absent signal was interpreted as ready");
    rejects([&]{device.immediate([](VkCommandBuffer){
        throw std::invalid_argument("Canceled recording");
    });},"Recording error did not propagate");
    ensure(device.latest()==start,"Canceled upload published work");
    const auto a=record(0,41);
    rejects([&]{pool.submitted({});},"Missing submission admitted");
    ensure(device.submit({"empty"},none)==VK_ERROR_INITIALIZATION_FAILED&&
           !none&&device.latest()==start,"Failed submission published a point");
    frame.submitRecorded(pool);
    const auto old=frame.point;
    frame.finish(pool,0);
    checkMarker(pool,a,41);
    const auto b=record(1,79);
    rejects([&]{pool.submitted(old);},"Accepted a stale completion point");
    rejects([&]{pool.submitted({old.timeline,old.value+1});},"Accepted unpublished work");
    {
        device.immediate([](VkCommandBuffer){});
        const TimelinePoint unrelated{old.timeline,device.latest()};
        rejects([&]{pool.submitted(unrelated);},"Accepted an unrelated batch submitted after recording");
        QueueGate gate(device);
        rejects([&]{pool.submitted({gate.handle,1});},"Accepted a foreign timeline");
        gate.hold();
        frame.submitRecorded(pool);
        gate.afterSubmit();
        const auto point=frame.point;
        const bool ordered=unrelated.value+1==point.value&&old.timeline==point.timeline;
        const auto polled=point.query(device.dev);
        const auto timed=device.wait(point,1'000'000);
        const bool pending=!pool.tryRead(b)&&!pool.retire(1);
        const bool prior=device.wait(old,0)==VK_SUCCESS;
        gate.release();
        frame.finish(pool,1);
        ensure(ordered&&polled==VK_NOT_READY&&timed==VK_TIMEOUT&&pending&&prior,
               "A blocked batch advanced the completion frontier");
        checkMarker(pool,b,79);
    }
    const auto canceled=record(0,88);
    pool.cancel();
    rejects([&]{(void)pool.tryRead(canceled);},"Canceled readback exposed its destination");
    const auto retry=record(0,91);
    frame.submitRecorded(pool);
    frame.finish(pool,0);
    checkMarker(pool,retry,91);
    ensure(frame.submissions==3&&device.latest()==start+4,"Wrong number of submissions");
}
void concurrent(Device& device){
    constexpr unsigned count=8;
    struct Producer {
        Frame frame;
        Resources pool;
        ReadTicket ticket;
        explicit Producer(Device& d,uint32_t marker):frame(d),pool(d,1){
            const auto item=pool.buffer(4,usage);
            pool.begin(frame.graph,0);
            auto id=pool.bind(item);
            pool.fill(id,marker);
            ticket=pool.readback(id);
            frame.record();
        }
    };
    std::array<std::unique_ptr<Producer>,count> producers;
    for(unsigned i=0;i<count;++i)producers[i]=std::make_unique<Producer>(device,100+i);
    auto start=device.latest();
    std::promise<void> release;
    auto signal=release.get_future().share();
    std::array<std::future<void>,count> workers;
    for(unsigned i=0;i<count;++i)workers[i]=std::async(std::launch::async,[&,i]{
        ensure(signal.wait_for(std::chrono::seconds(5))==std::future_status::ready,"Worker startup timed out");
        auto& producer=*producers[i];
        producer.frame.submitRecorded(producer.pool);
    });
    release.set_value();
    for(auto& f:workers)f.get();
    std::array<uint64_t,count> values{};
    for(unsigned i=0;i<count;++i)values[i]=producers[i]->frame.point.value;
    std::ranges::sort(values);
    for(unsigned i=0;i<count;++i)ensure(values[i]==start+i+1,"Duplicate or skipped timeline value");
    const auto last=TimelinePoint{producers[0]->frame.point.timeline,values.back()};
    STUDIO_VK(device.wait(last,limit));
    for(unsigned i=0;i<count;++i){
        auto& producer=*producers[count-1-i];
        ensure(producer.pool.retire(0),"Earlier batch did not retire with the last producer");
        checkMarker(producer.pool,producer.ticket,100+count-1-i);
        producer.frame.finish(producer.pool,0);
    }
}
void unlockedWait(Device& device){
    QueueGate gate(device);
    const auto start=device.latest();
    gate.hold();
    auto worker=std::async(std::launch::async,[&]{device.immediate([](VkCommandBuffer){});});
    const auto stop=std::chrono::steady_clock::now()+std::chrono::seconds(1);
    while(device.latest()==start&&std::chrono::steady_clock::now()<stop)std::this_thread::yield();
    // afterSubmit needs the same queue mutex as the immediate producer.
    // A wait while holding that lock will trip the independent watchdog.
    gate.afterSubmit();
    const bool pending=worker.wait_for(std::chrono::seconds(0))==std::future_status::timeout;
    gate.release();
    worker.get();
    ensure(pending&&device.latest()==start+1,"Immediate wait held the queue lock or never submitted");
}

// Hold the real queue, then use a finite mandatory delivery deadline. This
// exercises the same post-submit failure transfer as an unconfirmed host wait
// without simulating a driver error or exhausting device memory.
void interrupted(){
    Device d;
    d.init({},true,UINT32_MAX,14);
    std::weak_ptr<Buffer> imported,output;
    {
        Frame frame(d);
        QueueGate gate(d);
        auto pool=std::make_unique<Resources>(d,1);
        constexpr std::array<uint32_t,4> words{7,17,29,41};
        auto live=std::make_shared<Buffer>(d.buffer(16,usage,true));
        live->write(words.data(),16);
        imported=live;
        pool->begin(frame.graph,0);
        auto ext=pool->external({live->handle,0,16,usage},
            {queue(d),{VK_PIPELINE_STAGE_2_HOST_BIT,VK_ACCESS_2_HOST_WRITE_BIT},1,4},live);
        live.reset();
        const auto ticket=pool->readback(ext);
        gate.hold();
        frame.submit(*pool);
        auto src=d.buffer(16,usage,true);
        src.write(words.data(),16);
        auto dst=std::make_shared<Buffer>(d.buffer(16,usage,true,true));
        output=dst;
        bool interrupted=false;
        try{
            d.immediateFor(0,[&](VkCommandBuffer cmd){
                VkBufferCopy copy{0,0,16};
                vkCmdCopyBuffer(cmd,src.handle,dst->handle,1,&copy);
                VkMemoryBarrier2 release{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
                release.srcStageMask=VK_PIPELINE_STAGE_2_COPY_BIT;
                release.srcAccessMask=VK_ACCESS_2_TRANSFER_WRITE_BIT;
                release.dstStageMask=VK_PIPELINE_STAGE_2_HOST_BIT;
                release.dstAccessMask=VK_ACCESS_2_HOST_READ_BIT;
                VkDependencyInfo info{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
                info.memoryBarrierCount=1;info.pMemoryBarriers=&release;
                vkCmdPipelineBarrier2(cmd,&info);
            },src,dst);
        }catch(const std::runtime_error&){interrupted=true;}
        gate.afterSubmit();
        auto& held=d.failedSubmissions;
        ensure(interrupted&&held.pending()==1&&held.status()==VK_TIMEOUT&&
               !src.handle&&!dst&&!output.expired()&&!pool->tryRead(ticket),
               "Interrupted upload published, dropped storage or hid failure");
        pool.reset();
        ensure(held.pending()==2&&!imported.expired()&&!output.expired()&&
               !held.retire(d.dev,VK_ERROR_OUT_OF_HOST_MEMORY),
               "Interrupted graph dropped a reader before terminal status");
        TimelinePoint rejected{};
        ensure(d.submit({"interrupt",frame.cmd},rejected)==VK_TIMEOUT&&!rejected,
               "Pending device admitted more work");
        gate.release();
        STUDIO_VK(d.wait({frame.point.timeline,d.latest()},limit));
        auto verified=output.lock();
        ensure(verified&&!imported.expired(),"Independent owner missed final handoff");
        verified->invalidate();
        ensure(std::memcmp(verified->mapped,words.data(),16)==0,"Retained transfer data mismatch");
    }
    ensure(!imported.expired()&&!output.expired(),"Lease released without final authorization");
    d.destroy();
    const auto report=d.teardown();
    ensure(report.producer==VK_TIMEOUT&&report.firstWaitFailure==VK_SUCCESS&&
           report.finalWait==VK_SUCCESS&&report.result==VK_SUCCESS&&report.released&&report.attempts==1,
           "Failed to distinguish an interrupted handoff from final confirmation");
    ensure(imported.expired()&&output.expired()&&!d.failedSubmissions.pending(),
           "Retained resources survived device release");
    ensure(!d.validationErrors&&!d.validationWarnings,"Interrupted release diagnostics");
    std::printf("interrupted deadline_ns=0 pending_owners=2 released=2 verified_bytes=16\n");
}
void outstandingReference(){
    // A successful device-wide wait must not destroy an external lease,
    // nor an earlier ordinary reader, if the external proof was interrupted.
    Device d;
    d.init({},true,UINT32_MAX,14);
    struct Reference final:FailedSubmissions::Entry {
        FailedSubmissions& owner;
        unsigned checks{},releases{};
        VkResult result{VK_TIMEOUT};
        static VkResult check(Entry* entry)noexcept{
            auto& self=*static_cast<Reference*>(entry);
            ++self.checks;
            // Re-enter the registry to prove no owner lock spans the call.
            return self.owner.pending()==2?self.result:VK_ERROR_UNKNOWN;
        }
        static void release(Entry* entry,VkResult status)noexcept{
            if(status==VK_SUCCESS)++static_cast<Reference*>(entry)->releases;
        }
        Reference(Device& d,bool foreign):Entry(d.dev,release,foreign?check:nullptr),owner(d.failedSubmissions){}
    } external(d,true),reader(d,false);
    ensure(d.failedSubmissions.hold(external,VK_NOT_READY)&&d.failedSubmissions.hold(reader,VK_TIMEOUT),
           "Cannot enqueue retained foreign owner");
    bool rejected=false;
    try{d.destroy();}catch(const std::runtime_error&){rejected=true;}
    auto outcome=d.teardown();
    ensure(rejected&&!outcome.released&&outcome.attempts==2&&outcome.finalWait==VK_SUCCESS&&
           outcome.firstWaitFailure==VK_TIMEOUT&&outcome.result==VK_TIMEOUT&&external.checks==2&&
           d.failedSubmissions.pending()==2&&!reader.releases&&!external.releases&&d.dev,
           "Queue completion bypassed external ownership");
    external.result=VK_SUCCESS;
    d.destroy();d.destroy();
    ensure(d.teardown().released&&external.checks==3&&reader.releases==1&&external.releases==1&&
           !d.failedSubmissions.pending()&&!d.validationErrors&&!d.validationWarnings,
           "Failed to resume an interrupted external handoff");
}
// No foreign Vulkan call is issued. The registry receives an owner for a
// second live device, so waiting the first device cannot release that owner.
void foreignHandoff(){
    Device other;
    other.init({},true,UINT32_MAX,14);
    struct Token:FailedSubmissions::Entry {
        unsigned releases{};
        explicit Token(VkDevice device):Entry(device,[](Entry* token,VkResult status)noexcept{
            if(status==VK_SUCCESS)++static_cast<Token*>(token)->releases;
        }){}
    } token(other.dev);
    Device d;
    d.init({},true,UINT32_MAX,14);
    ensure(d.teardown().result==VK_NOT_READY&&d.failedSubmissions.hold(token,VK_ERROR_OUT_OF_HOST_MEMORY),
           "Expected a fresh unconfirmed owner");
    bool rejected=false;
    try{d.destroy();}catch(const std::runtime_error&){rejected=true;}
    const auto rejectedState=d.teardown();
    ensure(rejected&&rejectedState.result==VK_ERROR_INITIALIZATION_FAILED&&rejectedState.attempts==2&&
           rejectedState.producer==VK_ERROR_OUT_OF_HOST_MEMORY&&rejectedState.finalWait==VK_SUCCESS&&
           !rejectedState.released&&d.dev&&d.failedSubmissions.pending()==1&&!token.releases,
           "A foreign owner authorized release or an unbounded retry");
    ensure(d.failedSubmissions.retire(other.dev,other.drain())&&token.releases==1,
           "Correct device could not discharge its owner");
    d.destroy();d.destroy();
    const auto recovered=d.teardown();
    ensure(recovered.result==VK_SUCCESS&&recovered.finalWait==VK_SUCCESS&&recovered.released&&
           recovered.attempts==3&&recovered.producer==VK_ERROR_OUT_OF_HOST_MEMORY&&token.releases==1,
           "Retry did not retain the original cause or repeated the handoff");
    other.destroy();
    ensure(!d.validationErrors&&!d.validationWarnings&&!other.validationErrors&&!other.validationWarnings,
           "Foreign handoff validation messages");
}
void timestampLayout(Device& d){
    auto checkRejected=[](auto action,const char* reason){
        try{action();}catch(const std::runtime_error&){return;}
        throw std::runtime_error(reason);
    };
    TimestampLayout layout;
    ensure(layout.queries(3)==3&&!layout.scratch(3),"Scalar queries acquired padding");
    layout.includeMask(5);layout.includeMask(1);layout.includeMask(0);
    ensure(layout.queries(3)==9&&layout.scratch(2)==2,"Lost sparse view indices or read unused queries");
    checkRejected([&]{layout.queries(UINT32_MAX);},"Wrapped query allocation");
    if(!d.timestampBits)return;
    VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    info.queryType=VK_QUERY_TYPE_TIMESTAMP;info.queryCount=layout.queries(3);
    VkQueryPool pool{};
    STUDIO_VK(vkCreateQueryPool(d.dev,&info,nullptr,&pool));
    d.immediate([&](VkCommandBuffer cmd){
        layout.reset(cmd,pool,0,3);
        layout.stamp(cmd,pool,0,VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT);
        layout.stamp(cmd,pool,1,VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT);
    });
    std::array<uint64_t,2> ticks{};
    std::array<uint64_t,2> scratch{};
    checkRejected([&]{layout.read(d.dev,pool,0,ticks,std::span(scratch).first(1));},
                  "Undersized timestamp scratch");
    checkRejected([&]{layout.read(d.dev,pool,0,ticks,ticks);},"Aliased timestamp scratch");
    checkRejected([&]{layout.read(d.dev,pool,UINT32_MAX,ticks,scratch);},"Overflowing timestamp offset");
    STUDIO_VK(layout.read(d.dev,pool,0,ticks,scratch));
    std::array<uint64_t,1> second{};
    STUDIO_VK(layout.read(d.dev,pool,1,second,scratch));
    ensure(second[0]==ticks[1],"Nonzero logical first timestamp");
    const auto saved=ticks;
    // Padding can stay unavailable, but an unavailable logical query must
    // never expose stale scratch values as a complete new pair.
    ensure(layout.read(d.dev,pool,1,ticks,scratch)==VK_NOT_READY&&saved==ticks,
           "Missing logical query was accepted");
    vkDestroyQueryPool(d.dev,pool,nullptr);
}
void clocks(Device& device){
    constexpr VkExtensionProperties unsupported[]={{"VK_KHR_swapchain",1}};
    constexpr VkExtensionProperties entries[]={
        {VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME,1},
        {VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME,1}};
    ensure(!calibratedClockExtension(CalibratedClock::None)&&
           chooseCalibratedClock(unsupported)==CalibratedClock::None&&
           chooseCalibratedClock(std::span(entries).first(1))==CalibratedClock::EXT&&
           chooseCalibratedClock(entries)==CalibratedClock::KHR,"Invalid timestamp extension selection");
    uint32_t count=0;
    STUDIO_VK(vkEnumerateDeviceExtensionProperties(device.gpu,nullptr,&count,nullptr));
    std::vector<VkExtensionProperties> extensions(count);
    STUDIO_VK(vkEnumerateDeviceExtensionProperties(device.gpu,nullptr,&count,extensions.data()));
    const auto expected=device.timestampBits?chooseCalibratedClock(extensions):CalibratedClock::None;
    ensure(device.calibratedClock==expected,"Unsupported timestamp feature advertised");
    if(expected==CalibratedClock::None)return;
    const auto name=expected==CalibratedClock::KHR?"vkGetCalibratedTimestampsKHR":"vkGetCalibratedTimestampsEXT";
    const auto sample=reinterpret_cast<PFN_vkGetCalibratedTimestampsKHR>(vkGetDeviceProcAddr(device.dev,name));
    ensure(sample!=nullptr,"The selected device clock was not enabled");
    VkCalibratedTimestampInfoKHR info{VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_KHR};
    info.timeDomain=VK_TIME_DOMAIN_DEVICE_KHR;
    uint64_t tick{},error{};
    STUDIO_VK(sample(device.dev,1,&info,&tick,&error));
}
struct OwnerResult {
    unsigned count{};
    bool retainedDevice{};
};
class FailedUpload final:public FailedSubmissions::Entry {
    Device& device;
    OwnerResult& result;
    Buffer buffer;
    static void release(Entry* entry,VkResult done)noexcept{
        std::unique_ptr<FailedUpload> self(static_cast<FailedUpload*>(entry));
        auto& device=self->device;
        // A callback is allowed to re-enter the queue owner. Holding either
        // registry lock during release would deadlock this independent test.
        self->result.retainedDevice=done==VK_SUCCESS&&device.dev&&device.allocator&&
            self->buffer.handle&&!device.failedSubmissions.pending()&&device.drain()==VK_SUCCESS;
        ++self->result.count;
    }
public:
    FailedUpload(Device& device,OwnerResult& state):Entry(device.dev,release),
        device(device),result(state),buffer(device.buffer(16,usage)){}
};
void failedOwner(Device& device,OwnerResult& state){
    Frame frame(device);
    frame.graph.cut("Failed producer",[](VkCommandBuffer){});
    frame.record();
    auto held=std::make_unique<FailedUpload>(device,state);
    auto& pending=device.failedSubmissions;
    ensure(pending.hold(*held,VK_ERROR_OUT_OF_DEVICE_MEMORY),"Could not hand off failed producer");
    held.release();
    const auto start=device.latest();
    TimelinePoint result{};
    ensure(device.submit({"test",frame.cmd},result)==VK_ERROR_OUT_OF_DEVICE_MEMORY&&
           !result&&device.latest()==start,"Failed owner admitted new work");
    ensure(!pending.retire(device.dev,VK_TIMEOUT)&&!pending.retire({},VK_SUCCESS)&&
           pending.pending()==1&&!state.count,"An unproven wait released producer storage");
}
}
int main()try{
    interrupted();
    foreignHandoff();
    outstandingReference();
    OwnerResult state;
    studio::Device device;
    device.init({},true,UINT32_MAX,14);
    clocks(device);
    timestampLayout(device);
    handovers(device);
    transitions(device);
    concurrent(device);
    unlockedWait(device);
    std::printf("timeline submissions=%llu producers=8 pending=1 timeout=1 stale=1 retry=1 unlocked=1\n",device.latest());
    failedOwner(device,state);
    device.destroy();
    device.destroy();
    const auto report=device.teardown();
    studio::ensure(report.producer==VK_ERROR_OUT_OF_DEVICE_MEMORY&&report.finalWait==VK_SUCCESS&&
                   report.result==VK_SUCCESS&&report.released&&report.attempts==1,
                   "Repeat destroy replaced the original fault");
    studio::ensure(state.count==1&&state.retainedDevice,"Invalid final device handoff");
    studio::ensure(!device.validationErrors&&!device.validationWarnings,"Timeline validation messages");
    return 0;
}catch(const std::exception& e){
    std::fprintf(stderr,"Timeline test: %s\n",e.what());return 1;
}
