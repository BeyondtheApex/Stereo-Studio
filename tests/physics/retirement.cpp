#include "physics/SimulationStream.hpp"
#include "physics/PhysicsBuffers.hpp"
#include "Download.hpp"
#include "SubmissionGate.hpp"

#include <future>
#include <string_view>
#include <thread>

// Replace imports in this test executable only. The production library has
// no injection interface, hooks, conditionals or extra dispatch on submit.
// Rigid reads and their timeline signal now form one queue submission.
// Force the remaining multi-submit failure path with a real delayed load.
// The rejected status wait never consumes its binary signal on the device.
namespace fault {
enum class Failure { Single, Marker, Wait, Lost };
struct Injection {
    Failure failure;
    VkBuffer retainedBuffer{};
    VkFence marker{};
    unsigned rejected{},attempts{},waited{};
    bool nested{};
    std::atomic_uint destroyed{};
    std::atomic_bool entered{};
};
static Injection* active{};

// Log both SDK batch signals and independent load/copy submissions. The
// SDK owns the asynchronous read fence. No second release fence is needed.
struct Sequence {
    studio::gpu::TimelinePoint last{};
    unsigned submissions{},fences{};
    bool ordered{true};
    void seen(VkSemaphore semaphore,uint64_t value,VkFence fence){
        ++submissions;
        fences+=fence!=VK_NULL_HANDLE;
        ordered&=semaphore && (!last || semaphore==last.timeline) && value==last.value+1;
        last={semaphore,value};
    }
};
static Sequence* sequence{};

static bool batch(physx::PxScene& scene,physx::PxVulkanContext& context,const physx::PxVulkanRigidRead& read,
                  const physx::PxVulkanSceneReadSubmission& sub) {
    const bool ok=physx::PxReadVulkanSceneBatch(scene,context,read,sub);
    if(ok&&sequence&&sub.asynchronous)sequence->seen(sub.timeline,sub.value,VK_NULL_HANDLE);
    return ok;
}

static bool loads(physx::PxScene& scene,physx::PxVulkanContext& context,physx::PxVulkanRigidWrite& write) {
    const bool accepted=physx::PxSubmitVulkanRigidDynamicWrite(scene,context,write);
    if(accepted&&active&&write.signal)active->retainedBuffer=write.data;
    return accepted;
}

static VkResult submit(physx::PxVulkanContext& context,const VkSubmitInfo& info,VkFence fence) {
    if(sequence){
        const auto* values=static_cast<const VkTimelineSemaphoreSubmitInfo*>(info.pNext);
        const bool signal=info.signalSemaphoreCount==1 && values &&
            values->sType==VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO && values->signalSemaphoreValueCount==1;
        sequence->seen(signal?*info.pSignalSemaphores:VK_NULL_HANDLE,signal?*values->pSignalSemaphoreValues:0,fence);
    }
    if(active&&active->retainedBuffer){
        if(info.waitSemaphoreCount&&info.signalSemaphoreCount){
            ++active->rejected;
            return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        }
        if(!info.waitSemaphoreCount&&!info.signalSemaphoreCount&&!info.commandBufferCount&&fence){
            ++active->attempts;
            active->marker=fence;
            if(active->failure==Failure::Marker||active->failure==Failure::Lost){
                const auto status=active->failure==Failure::Lost?VK_ERROR_DEVICE_LOST:VK_ERROR_OUT_OF_DEVICE_MEMORY;
                active->entered=true;
                return status;
            }
        }
    }
    return physx::PxSubmitVulkan(context,info,fence);
}
static VkResult submit2(physx::PxVulkanContext& context,const VkSubmitInfo2& info,VkFence fence) {
    if(sequence){
        const auto* signal=info.signalSemaphoreInfoCount==1 ? info.pSignalSemaphoreInfos : nullptr;
        sequence->seen(signal?signal->semaphore:VK_NULL_HANDLE,signal?signal->value:0,fence);
    }
    if(active&&active->retainedBuffer&&info.waitSemaphoreInfoCount&&info.signalSemaphoreInfoCount){
        ++active->rejected;
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    return physx::PxSubmitVulkan2(context,info,fence);
}
static VkResult wait(VkDevice device,uint32_t count,const VkFence* fences,VkBool32 all,uint64_t timeout) {
    if(active&&active->nested)++active->waited;
    if(active&&count==1&&active->marker&&*fences==active->marker) {
        active->entered=true;
        if(active->failure==Failure::Wait)return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    return vkWaitForFences(device,count,fences,all,timeout);
}
static void destroy(VkDevice device,VkBuffer buffer,const VkAllocationCallbacks* callbacks) {
    if(active&&buffer==active->retainedBuffer)++active->destroyed;
    vkDestroyBuffer(device,buffer,callbacks);
}
} // namespace fault

#define PxReadVulkanSceneBatch ::fault::batch
#define PxSubmitVulkanRigidDynamicWrite ::fault::loads
#define PxSubmitVulkan ::fault::submit
#define PxSubmitVulkan2 ::fault::submit2
#define vkWaitForFences ::fault::wait
#define vkDestroyBuffer ::fault::destroy
#include "physics/PhysicsBuffers.cpp"
#undef vkDestroyBuffer
#undef vkWaitForFences
#undef PxSubmitVulkan2
#undef PxSubmitVulkan
#undef PxSubmitVulkanRigidDynamicWrite
#undef PxReadVulkanSceneBatch

namespace {
using namespace studio_test;
using fault::Failure;

// The last slot contains only a copy. The earlier completed pose and
// earlier copy cannot prove that this last command buffer can be freed.
void published(const PhysicsDevice& d,Download& io){
    PhysicsConfig cfg;
    cfg.enableHand=cfg.enableProp=false;
    cfg.bodies={{.id=7,.position={-.34f,1.55f,.32f},.mass=.31f}};
    auto solver=std::make_unique<Physics>(d,cfg);
    const BodyLoad force{7,{.008f,0,0},{0,0,.0003f}};
    PhysicsInput in{};
    in.output=PhysicsOutput::AdvanceOnly;
    in.loads={&force,1};
    fault::Sequence log;
    fault::sequence=&log;
    const auto tick=solver->step(in);
    const auto original=solver->publish(0);
    const auto copy=solver->publish(1);
    const auto reuse=solver->publish(1);
    const auto earlier=log.last;
    if(earlier)vk(earlier.wait(d.device,10'000'000'000ull),"wait for earlier publication");
    std::future<void> closing;
    SubmissionGate gate(d,io.fence);
    const auto last=solver->publish(2);
    fault::sequence=nullptr;
    const bool pending=gate.pending() && log.last && log.last.query(d.device)==VK_NOT_READY &&
        log.last.wait(d.device,0)==VK_TIMEOUT;
    std::promise<void> started;
    auto entered=started.get_future();
    closing=std::async(std::launch::async,[&]{started.set_value();solver.reset();});
    entered.wait();
    const bool delayed=closing.wait_for(std::chrono::milliseconds(30))==std::future_status::timeout;
    const bool unlocked=std::unique_lock(*d.queueMutex,std::try_to_lock).owns_lock();
    gate.open();
    closing.get();
    std::printf("sync2=%u sequence=%u fences=%u latest=%llu pending=%u held=%u freeQueue=%u\n",
                unsigned(d.synchronization2),log.submissions,log.fences,
                static_cast<unsigned long long>(log.last.value),unsigned(pending),unsigned(delayed),unsigned(unlocked));
    check(tick.output==PhysicsOutput::AdvanceOnly && original.gpu.buffer && copy.gpu.buffer &&
          original.gpu.buffer!=copy.gpu.buffer && copy.gpu.buffer==reuse.gpu.buffer &&
          copy.gpu.buffer!=last.gpu.buffer,"deferred pose or repeated slot changed");
    check(log.ordered && earlier.value==3 && log.last.value==4 && log.submissions==4 && !log.fences,
          "expected one ticket per load, pose and two copies, no duplicate fence");
    check(pending&&delayed&&unlocked,"failed to retain the last pending slot outside queue lock");
}

// A frame can be the last owner of a published world. Release its lease
// under both terminal outcomes and hand off a second pre-existing producer
// from the callback. Recursive retirement and duplicate entries must fail.
struct LastReader final : gpu::FailedSubmissions::Entry {
    gpu::FailedSubmissions& registry;
    VkDevice device{};
    VkDevice foreign{};
    VkResult expected{};
    PhysicsRead reader;
    LastReader* additional{};
    LastReader* other{};
    unsigned calls{};
    bool checked{};
    LastReader(gpu::FailedSubmissions& owner,VkDevice d,VkDevice different,VkResult terminal)
        :Entry(d,release),registry(owner),device(d),foreign(different),expected(terminal){}
    static void release(Entry* item,VkResult terminal) noexcept {
        auto& self=*static_cast<LastReader*>(item);
        auto& owner=self.registry;
        ++self.calls;
        self.checked=terminal==self.expected&&owner.retiring(self.device)==terminal&&
            owner.retiring(self.foreign)==VK_NOT_READY&&owner.status()==VK_ERROR_OUT_OF_HOST_MEMORY&&
            !owner.retire(self.device,terminal)&&!owner.hold(self,VK_ERROR_OUT_OF_HOST_MEMORY);
        if(self.other&&owner.hold(*self.other,VK_ERROR_OUT_OF_DEVICE_MEMORY))self.checked=false;
        if(self.additional&&!owner.hold(*self.additional,VK_ERROR_OUT_OF_DEVICE_MEMORY))self.checked=false;
        self.reader.reset();
    }
};

void nested(const PhysicsDevice& d,VkResult terminal) {
    auto& owner=*d.failedSubmissions;
    const auto foreign=reinterpret_cast<VkDevice>(uintptr_t(1)); // never passed to Vulkan
    LastReader frame(owner,d.device,foreign,terminal),child(owner,d.device,foreign,terminal);
    LastReader other(owner,foreign,d.device,terminal);
    frame.additional=&child;
    frame.other=&other;
    PhysicsConfig cfg;
    cfg.enableHand=false;
    auto stream=std::make_unique<SimulationStream>(d,cfg,PhysicsStreamLimits{.singleReaders=1});
    PhysicsInput input{};
    input.output=PhysicsOutput::DeviceOnly;
    check(stream->step(input).status==PhysicsCommitStatus::Published,"Need an in-flight producer");
    frame.reader=stream->latest();
    stream.reset();
    check(frame.reader&&frame.reader->ready&&frame.reader->state.gpu.buffer,"Lost published world");
    fault::Injection probe{Failure::Single};
    probe.retainedBuffer=frame.reader->state.gpu.buffer;
    probe.nested=true;
    check(owner.hold(frame,VK_ERROR_OUT_OF_HOST_MEMORY)&&!owner.retire(foreign,terminal)&&
          owner.retiring(d.device)==VK_NOT_READY,"Wrong owner before terminal");
    vk(vkDeviceWaitIdle(d.device),"prove completion before nested retirement");
    fault::active=&probe;
    const bool retired=owner.retire(d.device,terminal);
    fault::active=nullptr;
    check(retired&&frame.checked&&child.checked&&frame.calls==1&&child.calls==1&&!other.calls,
          "Transitive owner handoff lost or duplicated");
    check(!owner.pending()&&owner.status()==VK_SUCCESS&&owner.retiring(d.device)==VK_NOT_READY&&
          !probe.waited&&probe.destroyed==1,"Nested world attempted a redundant wait or leaked");
    std::printf("nested terminal=%d callbacks=%u waits=%u released=%u\n",int(terminal),
                frame.calls+child.calls,probe.waited,probe.destroyed.load());
}

void exercise(const PhysicsDevice& d,Download& io,Failure failure,VkResult expected) {
    auto& owner=*d.failedSubmissions;
    PhysicsConfig cfg;
    cfg.enableHand=cfg.enableProp=false;
    cfg.enablePad=cfg.enableFluid=true;
    cfg.bodies={{.id=7,.position={-.34f,1.55f,.32f},.mass=.31f}};
    fault::Injection injection{failure};
    auto stream=std::make_unique<SimulationStream>(d,cfg,PhysicsStreamLimits{.singleReaders=1});
    PhysicsInput in{};
    in.output=PhysicsOutput::AdvanceOnly;
    const BodyLoad load{7,{.008f,0,0},{0,0,.0003f}};
    in.loads={&load,1};
    check(stream->step(in).status==PhysicsCommitStatus::Advanced,"Need a warmed load buffer");
    std::future<bool> cleanup;
    SubmissionGate gate(d,io.fence);
    fault::active=&injection;
    cleanup=std::async(std::launch::async,[&]{
        bool caught=false;
        try{(void)stream->step(in);}
        catch(const std::runtime_error& e){
            caught=std::string_view(e.what()).contains("physics publication failed");
        }
        const bool failed=stream->stats().failed;
        stream.reset();
        return caught&&failed;
    });
    const bool held=failure!=Failure::Single;
    const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(3);
    while(!injection.entered&&std::chrono::steady_clock::now()<until)std::this_thread::yield();
    const bool entered=injection.entered;
    const bool exited=cleanup.wait_until(held?until:std::chrono::steady_clock::now())==std::future_status::ready;
    bool independent=false;
    {
        std::unique_lock lock(*d.queueMutex,std::try_to_lock);
        if(lock){
            VkSubmitInfo noop{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            independent=vkQueueSubmit(d.queue,1,&noop,VK_NULL_HANDLE)==VK_SUCCESS;
        }
    }
    VkMemoryRequirements memory{};
    if(entered&&injection.retainedBuffer&&!injection.destroyed)
        vkGetBufferMemoryRequirements(d.device,injection.retainedBuffer,&memory);
    bool stopped=false,retained=false;
    if(held&&exited&&owner.status()==expected){
        retained=!owner.retire(VK_NULL_HANDLE,VK_SUCCESS)&&!owner.retire(d.device,VK_TIMEOUT)&&
                 owner.pending()==1&&owner.status()==expected;
        try{Physics denied(d,cfg);}
        catch(const std::runtime_error& e){
            stopped=std::string_view(e.what()).contains("device stopped");
        }
    }
    const bool valid=gate.pending()&&memory.size&&!injection.destroyed;
    const auto count=owner.pending();
    gate.open();
    const bool failed=cleanup.get();
    // The device is healthy. Simulate a terminal loss only AFTER a true idle.
    vk(vkDeviceWaitIdle(d.device),"prove completion before owner cleanup");
    const auto terminal=failure==Failure::Lost?VK_ERROR_DEVICE_LOST:VK_SUCCESS;
    const bool once=owner.retire(d.device,terminal)&&owner.retire(d.device,terminal)&&
                    !owner.pending()&&owner.status()==VK_SUCCESS&&injection.destroyed==1;
    fault::active=nullptr;
    std::printf("sync2=%u failure=%d held=%zu active=%u stopped=%u live=%llu freeQueue=%u retired=%u\n",
                unsigned(d.synchronization2),int(failure),count,unsigned(!exited),unsigned(stopped),
                static_cast<unsigned long long>(memory.size),unsigned(independent),unsigned(once));
    check(entered&&failed&&injection.rejected==1&&injection.attempts==1,"Missing induced failure");
    check(exited==held&&valid&&independent,"Recovery blocked the queue or destroyed live submission state");
    check(count==size_t(held)&&(!held||(stopped&&retained)),"Unknown completion admitted reuse");
    check(once,"Device owner did not release the world exactly once");
}
} // namespace

int main()try {
    for(bool modern:{false,true}){
        studio_test::TestDevice device;
        device.init(true,modern?VK_API_VERSION_1_4:VK_API_VERSION_1_2,true,modern);
        studio_test::Download io(device.borrowed);
        io.init();
        published(device.borrowed,io);
        exercise(device.borrowed,io,Failure::Single,VK_SUCCESS);
        exercise(device.borrowed,io,Failure::Marker,VK_ERROR_OUT_OF_DEVICE_MEMORY);
        exercise(device.borrowed,io,Failure::Wait,VK_ERROR_OUT_OF_HOST_MEMORY);
        exercise(device.borrowed,io,Failure::Lost,VK_ERROR_DEVICE_LOST);
        nested(device.borrowed,VK_SUCCESS);
        nested(device.borrowed,VK_ERROR_DEVICE_LOST);
    }
    studio_test::check(!studio_test::validationErrors&&!studio_test::validationWarnings,"Unexpected Vulkan diagnostics");
    return 0;
} catch(const std::exception& e) {
    std::fprintf(stderr,"FAIL %s\n",e.what());
    return 1;
}
