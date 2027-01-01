#include "PhysicsBuffers.hpp"
#include "gpu/Dispatch.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <cstdio>
#include <stdexcept>
#include <string>

namespace studio::physics_detail {
using namespace physx;
namespace {
constexpr uint32_t summaryShader[] = {
#include "contact_summary.inc"
};

void vkCheck(VkResult result, const char* action) {
    if (result!=VK_SUCCESS) throw std::runtime_error(std::string("Physics ")+action+
        " failed (VkResult "+std::to_string(static_cast<int>(result))+")");
}
void require(bool ok,const char* message) {
    if (!ok) throw std::runtime_error(message);
}
} // namespace

void PhysicsBuffers::allocate(Buffer& b,VkDeviceSize bytes,bool host,bool cached) {
    b.bytes=bytes;
    VkBufferCreateInfo create{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    create.usage=poseBufferUsage;
    create.sharingMode=VK_SHARING_MODE_EXCLUSIVE;
    create.size=bytes;
    VkBuffer handle{};
    vkCheck(vkCreateBuffer(device_, &create, nullptr, &handle),"createBuffer");
    b.handle=handle;
    const auto needs=reuse_.requirements(b.handle);
    const auto& req=needs.memory;
    uint32_t choice=UINT32_MAX;
    int best=-1;
    for (uint32_t i=0;i<memory_.memoryTypeCount;i++) {
        const auto bits=memory_.memoryTypes[i].propertyFlags;
        if (!(req.memoryTypeBits & (1u<<i))) continue;
        const VkMemoryPropertyFlags necessary=host ?
            (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT):VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
        if ((bits & necessary)!=necessary) continue;
        const int score=(cached && (bits & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) ? 4:0)+
            ((bits & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) ? 1:0);
        if (score>best) {choice=i; best=score;}
    }
    require(choice!=UINT32_MAX,"Physics buffer lacks compatible memory type");
    vkCheck(reuse_.bind(b.handle,needs,choice,b),"bind physics storage");
    b.local=bool(memory_.memoryTypes[choice].propertyFlags&VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if(b.local)localSize_+=b.allocation;
    if(host) {
        void* mapped{};
        vkCheck(vkMapMemory(device_,b.memory,0,VK_WHOLE_SIZE,0,&mapped),"mapMemory");
        b.host=mapped;
        mappedSize_+=b.allocation;
    }
}

void PhysicsBuffers::release(Buffer& b) {
    if(b.local)localSize_-=b.allocation;
    if(b.host){mappedSize_-=b.allocation;vkUnmapMemory(device_,b.memory);}
    if (b.handle) vkDestroyBuffer(device_,b.handle,nullptr);
    if (b.memory) reuse_.release(b);
    b={};
}

void PhysicsBuffers::init(const StudioSolverDevice& d,const PhysicsConfig& config,
                          PxVulkanContext* context,ActorKeys keys,uint32_t hand,uint32_t prop,std::span<const uint32_t> extras,
                          PhysicsPublishMetrics* profile) {
    context_=context;
    profile_=config.enableProfiling && context && profile;
    timings_=profile_ ? profile : nullptr;
    vkGetPhysicalDeviceMemoryProperties(d.physicalDevice,&memory_);
    extraCount_=static_cast<uint32_t>(extras.size());
    drawRigid_=config.enableProp || config.enableHand || extraCount_!=0;
    const auto count=extraCount_+2;
    // Keep the compact hand/prop ABI when these are the only dynamics.
    // Otherwise request custom poses first and copy only the two trailing
    // compatibility records, on device, in the existing summary submission.
    transforms_=extraCount_ ? sizeof(Poses) : offsetof(Poses,bodies);
    velocities_=extraCount_ ? transforms_+sizeof(PxTransform)*count : offsetof(Poses,velocity);
    angular_=extraCount_ ? velocities_+sizeof(PxVec3)*count : offsetof(Poses,angular);
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(d.physicalDevice,&properties);
    const auto poseBytes=context ? angular_+sizeof(PxVec3)*count : sizeof(Poses)+sizeof(PxTransform)*extraCount_;
    require(poseBytes<=properties.limits.maxStorageBufferRange,"Rigid pose array exceeds storage buffer capacity");
    poses_.resize(config.frameSlots);
    for (auto& pose:poses_) {
        allocate(pose,poseBytes,true,true);
        if (context && extraCount_ && !config.enableProp && !config.enableHand) {
            // A named-only step does not touch the hidden compatibility rows.
            const Poses empty{{PxTransform(PxIdentity),PxTransform(PxIdentity)},0,0,
                              {PxVec3(0),PxVec3(0)},{PxVec3(0),PxVec3(0)}};
            std::memcpy(pose.host,&empty,sizeof(empty));
        }
    }
    if (!context_) return;
    if (profile_) {
        uint32_t n=0;
        vkGetPhysicalDeviceQueueFamilyProperties(d.physicalDevice,&n,nullptr);
        std::vector<VkQueueFamilyProperties> families(n);
        vkGetPhysicalDeviceQueueFamilyProperties(d.physicalDevice,&n,families.data());
        timerBits_=families.at(d.family).timestampValidBits;
        timerPeriod_=properties.limits.timestampPeriod;
        if (timerBits_ && timerPeriod_>0) {
            VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
            info.queryType=VK_QUERY_TYPE_TIMESTAMP;
            info.queryCount=4;
            vkCheck(vkCreateQueryPool(device_,&info,nullptr,&timerPool_),"create publication timer");
        }
    }
    refresh_.resize(config.frameSlots);
    synchronization2_=d.synchronization2;
    traceCapabilities_=d.traceSubmissions!=0;
    if(traceCapabilities_)std::printf("capability_pose bytes=%llu storage_limit=%u slots=%u\n",
        static_cast<unsigned long long>(poseBytes),properties.limits.maxStorageBufferRange,config.frameSlots);
    calibratedTimestamps_=d.calibratedTimestamps;
    crossQueue_=d.consumer&&d.consumer!=d.queue;
    if(d.timelineSemaphore){
        VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
        type.semaphoreType=VK_SEMAPHORE_TYPE_TIMELINE;
        VkSemaphoreCreateInfo create{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,&type};
        vkCheck(vkCreateSemaphore(device_,&create,nullptr,&latest_.timeline),"create publication timeline");
    }
    allocate(indices_,count*sizeof(PxU32),true);
    auto* ids=static_cast<PxU32*>(indices_.host);
    if (!extras.empty()) std::memcpy(ids,extras.data(),extras.size_bytes());
    ids[extraCount_]=hand;
    ids[extraCount_+1]=prop;
    // Reserve a linear contact budget. A dense pile may exceed it. The
    // Direct header reports requiredBytes and makes that sample unknown.
    const uint32_t capacity=static_cast<uint32_t>(std::min<uint64_t>(properties.limits.maxStorageBufferRange,
                                        32u*1024u+config.bodies.size()*1024ull));
    allocate(contacts_,capacity,false);
    allocate(summary_,sizeof(ContactReport),true,true);
    keys.capacity=capacity;
    initSummary(d.family,keys);
}

void PhysicsBuffers::initSummary(uint32_t family,ActorKeys keys) {
    VkSemaphoreCreateInfo sem{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    vkCheck(vkCreateSemaphore(device_,&sem,nullptr,&loadReady_),"create load semaphore");
    VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    vkCheck(vkCreateFence(device_,&fenceInfo,nullptr,&fence_),"createFence");

    VkDescriptorSetLayoutBinding bindings[2]{};
    for (uint32_t i=0;i<2;i++) {
        bindings[i].binding=i;
        bindings[i].descriptorCount=1;
        bindings[i].descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[i].stageFlags=VK_SHADER_STAGE_COMPUTE_BIT;
    }
    contactProgram_.createLayout(bindings,{VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(ActorKeys)});
    contactProgram_.createCompute(summaryShader,"main");
    VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,2};
    VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool.poolSizeCount=1; pool.pPoolSizes=&size; pool.maxSets=1;
    vkCheck(vkCreateDescriptorPool(device_,&pool,nullptr,&descriptorPool_),"createDescriptorPool");
    VkDescriptorSetAllocateInfo sa{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    sa.descriptorPool=descriptorPool_; sa.descriptorSetCount=1; sa.pSetLayouts=&contactProgram_.descriptors;
    VkDescriptorSet set{};
    vkCheck(vkAllocateDescriptorSets(device_,&sa,&set),"allocateDescriptorSets");
    VkDescriptorBufferInfo buffers[2]={{contacts_.handle,0,contacts_.bytes},{summary_.handle,0,summary_.bytes}};
    VkWriteDescriptorSet writes[2]{};
    for (uint32_t i=0;i<2;i++) {
        writes[i].sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet=set;
        writes[i].dstBinding=i;
        writes[i].descriptorCount=1;
        writes[i].descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[i].pBufferInfo=&buffers[i];
    }
    vkUpdateDescriptorSets(device_,2,writes,0,nullptr);

    VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pi.flags=VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pi.queueFamilyIndex=family;
    vkCheck(reuse_.makePool(SceneReuse::Role::Publication,pi,commandPool_),"createCommandPool");
    VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    commands_.resize(extraCount_ ? poses_.size() : 1);
    ca.commandPool=commandPool_; ca.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ca.commandBufferCount=static_cast<uint32_t>(commands_.size());
    vkCheck(vkAllocateCommandBuffers(device_,&ca,commands_.data()),"allocateCommandBuffers");
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    for (size_t i=0;i<commands_.size();i++) {
        auto cmd=commands_[i];
        vkCheck(vkBeginCommandBuffer(cmd,&bi),"beginCommandBuffer");
        if (timerPool_) vkCmdWriteTimestamp(cmd,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,timerPool_,1);
        if (extraCount_) {
            // The rigid producer ends with a memory barrier. These three
            // destinations never overlap the raw Direct outputs.
            VkBufferCopy prefix[3]={
                {transforms_+extraCount_*sizeof(PxTransform),offsetof(Poses,bodies),sizeof(Poses::bodies)},
                {velocities_+extraCount_*sizeof(PxVec3),offsetof(Poses,velocity),sizeof(Poses::velocity)},
                {angular_+extraCount_*sizeof(PxVec3),offsetof(Poses,angular),sizeof(Poses::angular)}
            };
            vkCmdCopyBuffer(cmd,poses_[i].handle,poses_[i].handle,3,prefix);
        }
        contactProgram_.start(cmd,set,VK_SHADER_STAGE_COMPUTE_BIT,std::as_bytes(std::span(&keys,1)));
        gpu::DispatchGroups{{1,1,1}}.record(cmd);
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_TRANSFER_WRITE_BIT;
        mb.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_HOST_BIT,0,1,&mb,0,nullptr,0,nullptr);
        if (timerPool_) vkCmdWriteTimestamp(cmd,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,timerPool_,2);
        vkCheck(vkEndCommandBuffer(cmd),"endCommandBuffer");
    }
    if (timerPool_) {
        ca.commandBufferCount=1;
        vkCheck(vkAllocateCommandBuffers(device_,&ca,&beginReadTimer_),"allocate publication start");
        vkCheck(vkBeginCommandBuffer(beginReadTimer_,&bi),"begin publication start");
        // The previous use retired with the blocking batch. Nothing resets
        // these slots until all results have been consumed or skipped.
        vkCmdResetQueryPool(beginReadTimer_,timerPool_,0,4);
        vkCmdWriteTimestamp(beginReadTimer_,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,timerPool_,0);
        vkCheck(vkEndCommandBuffer(beginReadTimer_),"end publication start");
        // Query indices are contiguous in execution order. A scene read
        // without a snapshot ends inside the summary and needs no extra tail.
        auto end=[&](VkCommandBuffer& cmd,uint32_t index){
            vkCheck(vkAllocateCommandBuffers(device_,&ca,&cmd),"allocate publication end");
            vkCheck(vkBeginCommandBuffer(cmd,&bi),"begin publication end");
            vkCmdWriteTimestamp(cmd,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,timerPool_,index);
            vkCheck(vkEndCommandBuffer(cmd),"end publication end");
        };
        end(endRigidTimer_,1);
        end(endSnapshotTimer_,3);
    }
}

PhysicsGpuPose PhysicsBuffers::view(uint32_t slot) const {
    const auto& b=poses_.at(slot);
    return {b.handle,sizeof(Poses)+sizeof(PxTransform)*extraCount_,context_!=nullptr,slot,extraCount_};
}

std::span<const std::byte> PhysicsBuffers::mappedTransforms(uint32_t slot) const {
    if(!extraCount_)return {};
    const auto& b=poses_.at(slot);
    const size_t bytes=sizeof(PxTransform)*extraCount_;
    require(b.host && transforms_+bytes<=b.bytes,"Invalid mapped physics pose range");
    return {static_cast<const std::byte*>(b.host)+transforms_,bytes};
}

PhysicsGpuPose PhysicsBuffers::uploadCpu(const Poses& sample,uint32_t slot,std::span<const PxTransform> extra) const {
    auto* dst=static_cast<char*>(poses_.at(slot).host);
    std::memcpy(dst,&sample,sizeof(sample));
    require(extra.size()==extraCount_,"CPU pose count changed without a scene reset");
    if (!extra.empty()) std::memcpy(dst+transforms_,extra.data(),extra.size_bytes());
    return view(slot);
}

SolvedBody PhysicsBuffers::extra(uint32_t slot,uint32_t index) const {
    require(context_ && index<extraCount_,"Invalid Direct body slot");
    auto* src=static_cast<const char*>(poses_.at(slot).host);
    SolvedBody out;
    std::memcpy(&out.pose,src+transforms_+index*sizeof(PxTransform),sizeof(PxTransform));
    std::memcpy(&out.linear,src+velocities_+index*sizeof(PxVec3),sizeof(PxVec3));
    std::memcpy(&out.angular,src+angular_+index*sizeof(PxVec3),sizeof(PxVec3));
    return out;
}

void PhysicsBuffers::applyLoads(PxScene& scene,std::span<const DeviceLoad> batch) {
    if (batch.empty()) return;
    require(!loadsPending_ && batch.size()<=extraCount_+1,"Invalid GPU load batch");
    if (!loads_.handle) {
        const auto capacity=extraCount_+1;
        allocate(loadIds_,capacity*sizeof(PxU32),true);
        allocate(loads_,sizeof(uint32_t)+2*capacity*sizeof(PxVec3),true);
    }
    const auto count=static_cast<uint32_t>(batch.size());
    void* ids=loadIds_.host;
    auto* forces=static_cast<char*>(loads_.host)+sizeof(uint32_t);
    auto* torques=forces+sizeof(PxVec3)*count;
    for (uint32_t i=0;i<count;i++) {
        static_cast<PxU32*>(ids)[i]=batch[i].node;
        std::memcpy(forces+i*sizeof(PxVec3),&batch[i].force,sizeof(PxVec3));
        std::memcpy(torques+i*sizeof(PxVec3),&batch[i].torque,sizeof(PxVec3));
    }
    PxVulkanRigidWrite request;
    request.count=count;
    request.indices=loadIds_.handle;
    request.indexBytes=loadIds_.bytes;
    request.data=loads_.handle;
    request.dataBytes=loads_.bytes;
    request.offsets[PxRigidDynamicGPUAPIWriteType::eFORCE]=sizeof(uint32_t);
    request.offsets[PxRigidDynamicGPUAPIWriteType::eTORQUE]=sizeof(uint32_t)+sizeof(PxVec3)*count;
    request.statusOffset=0;
    request.signal=loadReady_;
    // The next solve observes the queued write. Interactive mode shares
    // the summary fence. A visual-only step consumes the signal earlier.
    require(PxSubmitVulkanRigidDynamicWrite(scene,*context_,request),"Direct load request rejected");
    loadsPending_=true;
    pending_=true;
}

void PhysicsBuffers::consumeLoadStatus() {
    loadsPending_=false;
    require(*static_cast<const uint32_t*>(loads_.host)==0,"Device rejected a load batch");
}

// A visual-only tick has no contact reduction to consume loadReady_. Queue
// that wait before simulate, on the same queue, so the normal fetch retires
// the input. SceneWrite already publishes the status to HOST, and the
// coherent mapping must only be read once this submission has completed.
void PhysicsBuffers::queueLoadStatus() {
    require(loadsPending_,"missing queued load status");
    loadPoint_=submitPoint({},loadReady_);
}

void PhysicsBuffers::finishLoadStatus() {
    finishCopy(loadPoint_);
    loadPoint_={};
    consumeLoadStatus();
    if (profile_) timings_->hostBytes=sizeof(uint32_t);
}

// The SDK and our final batch share one queue. A confirmed later host
// read retires its whole prefix. It never releases a reader's lease.
void PhysicsBuffers::finishCopy(gpu::TimelinePoint point) {
    using Clock=std::chrono::steady_clock;
    if(point && point.value<=completed_)return;
    require(bool(point)||fenceSubmitted_,"Missing copy completion");
    const auto status=point ? point.query(device_) : vkGetFenceStatus(device_,fence_);
    if(status==VK_NOT_READY) {
        const auto before=profile_ ? Clock::now() : Clock::time_point{};
        constexpr uint64_t timeout=10'000'000'000ull;
        vkCheck(point ? point.wait(device_,timeout) : vkWaitForFences(device_,1,&fence_,VK_TRUE,timeout),
                "retire pending copy");
        if(profile_){
            ++timings_->hostWaits;
            timings_->waitMs+=std::chrono::duration<double,std::milli>(Clock::now()-before).count();
        }
    }else vkCheck(status,"check transfer completion");
    if(point)completed_=point.value;
    else fenceSubmitted_=pending_=false;
}

// The caller already owns the slot exclusively. Check the previous writer
// before resetting its command buffer or replacing its public point.
void PhysicsBuffers::acquireSlot(uint32_t slot) {
    auto& point=refresh_.at(slot).ready;
    if(point)finishCopy(point);
    point={};
}

PhysicsGpuPose PhysicsBuffers::deviceView(uint32_t slot) {
    if (!drawRigid_) return {VK_NULL_HANDLE,0,false,slot,0};
    if (visual_.empty()) visual_.resize(poses_.size());
    auto& out=visual_.at(slot);
    const auto bytes=sizeof(Poses)+extraCount_*sizeof(PxTransform);
    if (!out.pose.handle) allocate(out.pose,bytes+(extraCount_?sizeof(Poses::bodies):0),false);
    return {out.pose.handle,bytes,true,slot,extraCount_};
}

// Exactly one producer advances this semaphore. All queue calls stay within
// PhysX's shared owner protocol. A value becomes visible only after successful
// submission, and names the final batch (including any dynamics copies).
gpu::TimelinePoint PhysicsBuffers::submitPoint(std::span<const VkCommandBuffer> commands,VkSemaphore wait) {
    require(commands.empty()==(wait!=VK_NULL_HANDLE) && commands.size()<=1 && latest_.value!=UINT64_MAX &&
            !fenceSubmitted_,"Expected a copy or a load status wait");
    const VkSemaphore published=latest_.timeline;
    const VkFence done=published ? VK_NULL_HANDLE : fence_;
    if(done)vkCheck(vkResetFences(device_,1,&fence_),"reset synchronous completion");
    const uint64_t next=latest_.value+1;
    const uint32_t count=uint32_t(commands.size());
    if(synchronization2_){
        VkCommandBufferSubmitInfo command{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
        if(count)command.commandBuffer=commands.front();
        VkSemaphoreSubmitInfo before{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
        before.semaphore=wait;
        before.stageMask=VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        VkSemaphoreSubmitInfo signal{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
        signal.semaphore=published;
        signal.value=next;
        signal.stageMask=VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        VkSubmitInfo2 info{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
        info.commandBufferInfoCount=count;
        info.pCommandBufferInfos=&command;
        if(wait){info.waitSemaphoreInfoCount=1;info.pWaitSemaphoreInfos=&before;}
        if(published){info.signalSemaphoreInfoCount=1;info.pSignalSemaphoreInfos=&signal;}
        vkCheck(PxSubmitVulkan2(*context_,info,done),"submit synchronized physics publication");
    }else{
        // Core 1.2 uses the same point. The SDK's load signal is binary.
        const uint64_t ignored=0;
        VkTimelineSemaphoreSubmitInfo values{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
        values.waitSemaphoreValueCount=wait?1u:0u;
        values.pWaitSemaphoreValues=&ignored;
        values.signalSemaphoreValueCount=1;
        values.pSignalSemaphoreValues=&next;
        const VkPipelineStageFlags stage=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        info.commandBufferCount=count;
        info.pCommandBuffers=commands.data();
        if(wait){
            info.waitSemaphoreCount=1;
            info.pWaitSemaphores=&wait;
            info.pWaitDstStageMask=&stage;
        }
        if(published){
            info.pNext=&values;
            info.signalSemaphoreCount=1;
            info.pSignalSemaphores=&published;
        }
        vkCheck(PxSubmitVulkan(*context_,info,done),"submit physics publication");
    }
    if(traceCapabilities_)std::printf("capability_submit route=publication timeline=%u sync2=%u point=%llu\n",
        unsigned(bool(published)),unsigned(synchronization2_),published?next:0ull);
    if(published)latest_.value=next;
    fenceSubmitted_=pending_=bool(done);
    return latest_;
}

gpu::TimelinePoint PhysicsBuffers::publish(uint32_t slot,std::span<const VkCommandBuffer> commands,VkSemaphore wait) {
    auto& point=refresh_[slot].ready;
    require(!point,"Publication slot still has a producer");
    point=submitPoint(commands,wait);
    // A caller without the timeline feature receives a completed sample.
    if(!point)finishCopy({});
    return point;
}

PhysicsGpuPose PhysicsBuffers::publishDevice(PxScene& scene,uint32_t slot,VkCommandBuffer snapshot) {
    using Clock=std::chrono::steady_clock;
    const auto view=deviceView(slot);
    if (!drawRigid_ && !snapshot) return view;
    if (visual_.empty()) visual_.resize(poses_.size());
    auto& out=visual_.at(slot);
    require(!loadsPending_,"Unretired load before visual publication");
    if (extraCount_ && !out.prefix) {
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai.commandPool=commandPool_; ai.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY; ai.commandBufferCount=1;
        vkCheck(vkAllocateCommandBuffers(device_,&ai,&out.prefix),"visual prefix command");
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        vkCheck(vkBeginCommandBuffer(out.prefix,&bi),"begin visual prefix");
        const VkBufferCopy copy{transforms_+sizeof(PxTransform)*extraCount_,0,sizeof(Poses::bodies)};
        vkCmdCopyBuffer(out.prefix,out.pose.handle,out.pose.handle,1,&copy);
        vkCheck(vkEndCommandBuffer(out.prefix),"end visual prefix");
    }

    const auto before=profile_ ? Clock::now() : Clock::time_point{};
    if (drawRigid_) {
        PxVulkanRigidRead rr;
        rr.count=extraCount_+2;
        rr.indices=indices_.handle; rr.indexBytes=indices_.bytes;
        rr.data=out.pose.handle; rr.dataBytes=out.pose.bytes;
        rr.offsets[PxRigidDynamicGPUAPIReadType::eGLOBAL_POSE]=transforms_;
        rr.statusOffset=offsetof(Poses,status);
        PxVulkanSceneReadSubmission sub;
        readBatch(scene,slot,rr,sub,snapshot,true);
        if (profile_) timings_->poseBytes=rr.count*sizeof(PxTransform)+sizeof(uint32_t);
    } else {
        // A dynamics-only view has no rigid producer. Submit its copy directly.
        publish(slot,{&snapshot,1},VK_NULL_HANDLE);
    }
    if (profile_) {
        const auto elapsed=std::chrono::duration<double,std::milli>(Clock::now()-before).count();
        if (drawRigid_ && !latest_.timeline) timings_->waitMs+=elapsed;
        else timings_->summarySubmitMs=elapsed;
    }
    return view;
}

// A single persistent mapped pair is the per-tick report cache. Later
// diagnostic requests append missing lanes, preserving existing values.
uint32_t* PhysicsBuffers::jointIndices() {
    if (!jointIds_.handle) {
        const VkDeviceSize capacity=VkDeviceSize(extraCount_)+3;
        allocate(jointIds_,capacity*sizeof(PxU32),true);
        allocate(jointResults_,sizeof(PxU32)+capacity*2*sizeof(PxVec3),true,true);
    }
    return static_cast<uint32_t*>(jointIds_.host);
}

PxVulkanD6Read PhysicsBuffers::jointQuery(uint32_t start,uint32_t count) const {
    const VkDeviceSize capacity=VkDeviceSize(extraCount_)+3;
    PxVulkanD6Read request;
    request.indices=jointIds_.handle; request.indexBytes=jointIds_.bytes;
    request.indexOffset=VkDeviceSize(start)*sizeof(PxU32);
    request.data=jointResults_.handle; request.dataBytes=jointResults_.bytes;
    request.count=count;
    request.statusOffset=0;
    request.offsets[PxD6JointGPUAPIReadType::eJOINT_FORCE]=sizeof(PxU32)+start*sizeof(PxVec3);
    request.offsets[PxD6JointGPUAPIReadType::eJOINT_TORQUE]=sizeof(PxU32)+(capacity+start)*sizeof(PxVec3);
    return request;
}

void PhysicsBuffers::requestJoints(PxScene& scene,uint32_t start,uint32_t count,bool merge) {
    const VkDeviceSize capacity=VkDeviceSize(extraCount_)+3;
    require(!jointPending_ && count && start+VkDeviceSize(count)<=capacity,"invalid joint report span");
    if (merge) {
        jointStart_=start;
        jointCount_=count;
        jointPending_=true;
        return;
    }
    auto request=jointQuery(start,count);
    require(PxGetVulkanD6JointData(scene,*context_,request),"Direct joint report request rejected");
    require(!*static_cast<const uint32_t*>(jointResults_.host),"invalid Direct joint reports");
}

JointValue PhysicsBuffers::jointValue(uint32_t lane) const {
    const auto* base=static_cast<const char*>(jointResults_.host)+sizeof(PxU32);
    const size_t capacity=size_t(extraCount_)+3;
    JointValue value;
    std::memcpy(&value.force,base+lane*sizeof(PxVec3),sizeof(PxVec3));
    std::memcpy(&value.torque,base+(capacity+lane)*sizeof(PxVec3),sizeof(PxVec3));
    return value;
}

// The producer owns the entire batch, including optional pose repacking,
// dynamics copies and the signal consumed by readers. Never advertise a
// reserved point on a rejected read. A blocking batch also retires its prefix.
void PhysicsBuffers::readBatch(PxScene& scene,uint32_t slot,const PxVulkanRigidRead& rr,
                               PxVulkanSceneReadSubmission& sub,VkCommandBuffer snapshot,bool deviceOnly) {
    auto& point=refresh_[slot].ready;
    require(!point && !fenceSubmitted_ && !sub.count && !(deviceOnly && sub.contacts),
            "Invalid Direct publication slot or tail");
    VkCommandBuffer commands[3]{};
    if (!deviceOnly && timerPool_) sub.prefix=beginReadTimer_;
    if (sub.contacts) commands[sub.count++]=commands_[extraCount_ ? slot : 0];
    if (deviceOnly && visual_[slot].prefix) commands[sub.count++]=visual_[slot].prefix;
    if (snapshot) commands[sub.count++]=snapshot;
    if (!deviceOnly && timerPool_) {
        if (snapshot) commands[sub.count++]=endSnapshotTimer_;
        else if (!sub.contacts) commands[sub.count++]=endRigidTimer_;
    }
    sub.after=commands;
    if (crossQueue_ || (deviceOnly && latest_.timeline)) {
        require(latest_.timeline && latest_.value!=UINT64_MAX,"Invalid Direct publication timeline");
        sub.timeline=latest_.timeline;
        sub.value=latest_.value+1;
        sub.asynchronous=deviceOnly;
    }
    require(PxReadVulkanSceneBatch(scene,*context_,rr,sub),"Direct scene publication failed");
    // PxReadVulkanSceneBatch uses VkSubmitInfo even on a synchronization2
    // device. Report this successful batch independently from submitPoint.
    if(traceCapabilities_)std::printf("capability_submit route=scene timeline=%u sync2=0 point=%llu\n",
        unsigned(bool(sub.timeline)),static_cast<unsigned long long>(sub.value));
    if (sub.timeline) {
        latest_.value=sub.value;
        point=latest_;
    }
    if (!sub.asynchronous) {
        completed_=latest_.value;
        pending_=false;
        if (deviceOnly && profile_) ++timings_->hostWaits;
    }
}

void PhysicsBuffers::readTimes(bool summary,bool snapshot) {
    // A prefix and tail in the same read submission bracket all producers.
    // Only query initialized slots. No extra GPU submission or host wait.
    uint64_t stamps[4]{};
    const uint32_t count=snapshot ? 4u : summary ? 3u : 2u;
    const auto r=vkGetQueryPoolResults(device_,timerPool_,0,count,sizeof(stamps),
                                       stamps,sizeof(uint64_t),VK_QUERY_RESULT_64_BIT);
    if (r==VK_NOT_READY) return;
    vkCheck(r,"get publication timestamps");
    auto& t=*timings_;
    const uint64_t mask=UINT64_MAX>>(64-timerBits_);
    t.timestampValidBits=timerBits_;
    t.timestampPeriodNs=timerPeriod_;
    t.beginTicks=stamps[0]&mask;
    t.readyTicks=stamps[count-1]&mask;
    if (summary) {
        const double scale=timerPeriod_*1e-6;
        t.summaryStartTicks=stamps[1]&mask;
        t.summaryGpuMs=double((stamps[2]-stamps[1])&mask)*scale;
        if (snapshot) t.snapshotGpuMs=double((stamps[3]-stamps[2])&mask)*scale;
    }
    t.readyValid=true;
    t.calibratedTimestamps=calibratedTimestamps_;
}

PhysicsGpuPose PhysicsBuffers::readNamed(PxScene& scene,uint32_t slot) {
    using Clock=std::chrono::steady_clock;
    const auto& pose=poses_.at(slot);
    PxVulkanRigidRead rr;
    rr.count=extraCount_;
    rr.indices=indices_.handle; rr.indexBytes=indices_.bytes;
    rr.data=pose.handle; rr.dataBytes=pose.bytes;
    rr.offsets[PxRigidDynamicGPUAPIReadType::eGLOBAL_POSE]=transforms_;
    rr.offsets[PxRigidDynamicGPUAPIReadType::eLINEAR_VELOCITY]=velocities_;
    rr.offsets[PxRigidDynamicGPUAPIReadType::eANGULAR_VELOCITY]=angular_;
    rr.statusOffset=offsetof(Poses,status);
    const auto start=profile_ ? Clock::now() : Clock::time_point{};
    PxVulkanSceneReadSubmission sub;
    readBatch(scene,slot,rr,sub);
    uint32_t status;
    std::memcpy(&status,static_cast<const char*>(pose.host)+rr.statusOffset,sizeof(status));
    require(status==0,"Invalid Direct named body status");
    if (timerPool_) readTimes(false,false);
    if (profile_) {
        timings_->waitMs+=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
        ++timings_->hostWaits;
        timings_->poseBytes=rr.count*(sizeof(PxTransform)+2*sizeof(PxVec3))+sizeof(uint32_t);
        timings_->hostBytes=sizeof(uint32_t); // status, before on-demand CPU access
    }
    return view(slot);
}

SolvedBody PhysicsBuffers::readBody(PxScene& scene,uint32_t index,uint64_t generation,uint64_t tick) {
    // Explicit CPU requests get an independent one-body snapshot. Never
    // map, patch or wait on the graphics slot just to answer this query.
    struct Body {PxTransform pose; PxVec3 linear,angular; uint32_t status;};
    static_assert(sizeof(Body)==56);
    require(index<extraCount_+2,"body index outside Direct publication");
    if (saved_.empty()) saved_.resize(extraCount_+2);
    auto& cached=saved_[index];
    if (cached.generation==generation && cached.tick==tick) return cached.value;
    if (!requestedBody_.handle) {
        try {allocate(requestedBody_,sizeof(Body),true,true);}
        catch (...) {release(requestedBody_); throw;}
    }
    PxVulkanRigidRead rr;
    rr.count=1;
    rr.indices=indices_.handle; rr.indexBytes=indices_.bytes; rr.indexOffset=sizeof(PxU32)*index;
    rr.data=requestedBody_.handle; rr.dataBytes=requestedBody_.bytes;
    rr.offsets[PxRigidDynamicGPUAPIReadType::eGLOBAL_POSE]=offsetof(Body,pose);
    rr.offsets[PxRigidDynamicGPUAPIReadType::eLINEAR_VELOCITY]=offsetof(Body,linear);
    rr.offsets[PxRigidDynamicGPUAPIReadType::eANGULAR_VELOCITY]=offsetof(Body,angular);
    rr.statusOffset=offsetof(Body,status);
    require(PxGetVulkanRigidDynamicData(scene,*context_,rr),"explicit body request rejected");
    Body out;
    std::memcpy(&out,requestedBody_.host,sizeof(out));
    require(out.status==0 && out.pose.isValid() && out.linear.isFinite() && out.angular.isFinite(),"invalid body read");
    if (profile_) ++bodyReadbacks_;
    cached={generation,tick,{out.pose,out.linear,out.angular}};
    return cached.value;
}

// A second display frame for the same tick must not fetch the solver or
// replay events. Keep the previous solved slot as the authoritative host
// view; only shader-visible bytes need to be replicated, in queue order.
void PhysicsBuffers::replicate(uint32_t source,uint32_t target,const DynamicsState& from,const DynamicsState& to,bool deviceOnly) {
    require(source!=target,"Pose replication requires distinct slots");
    acquireSlot(target);
    if (deviceOnly && !drawRigid_ && !from.pad.buffer && !from.fluid.buffer) return;
    auto& r=refresh_[target];
    if (!r.command) {
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai.commandPool=commandPool_; ai.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY; ai.commandBufferCount=1;
        vkCheck(vkAllocateCommandBuffers(device_,&ai,&r.command),"allocate slot copy");
    }
    if (r.source!=source || r.deviceOnly!=deviceOnly) {
        vkCheck(vkResetCommandBuffer(r.command,0),"reset slot copy command");
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        vkCheck(vkBeginCommandBuffer(r.command,&begin),"begin slot copy");
        VkMemoryBarrier prior{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        prior.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_TRANSFER_WRITE_BIT;
        prior.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT|VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(r.command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT,0,1,&prior,0,nullptr,0,nullptr);
        auto copy=[&](const VkDescriptorBufferInfo& a,const VkDescriptorBufferInfo& b) {
            if (!a.buffer) return;
            require(b.buffer && a.range==b.range,"Mismatched publication slots");
            VkBufferCopy region{a.offset,b.offset,a.range};
            vkCmdCopyBuffer(r.command,a.buffer,b.buffer,1,&region);
        };
        const auto src=deviceOnly ? deviceView(source) : view(source);
        const auto dst=deviceOnly ? deviceView(target) : view(target);
        copy({src.buffer,0,src.bytes},{dst.buffer,0,dst.bytes});
        copy(from.pad,to.pad);
        copy(from.fluid,to.fluid);
        // Protect the source if a later solve reuses it before display.
        VkMemoryBarrier after{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        after.srcAccessMask=VK_ACCESS_TRANSFER_READ_BIT|VK_ACCESS_TRANSFER_WRITE_BIT;
        after.dstAccessMask=VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(r.command,VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0,1,&after,0,nullptr,0,nullptr);
        vkCheck(vkEndCommandBuffer(r.command),"end slot copy");
        r.source=source;
        r.deviceOnly=deviceOnly;
    }
    publish(target,{&r.command,1},VK_NULL_HANDLE);
}

Readback PhysicsBuffers::read(PxScene& scene,uint32_t slot,uint32_t maxPairs,VkCommandBuffer snapshot) {
    using Clock=std::chrono::steady_clock;
    const auto before=profile_ ? Clock::now() : Clock::time_point{};
    Readback out;
    out.gpu=view(slot);
    const auto& pose=poses_[slot];
    PxVulkanRigidRead rr;
    rr.count=2+extraCount_;
    rr.indices=indices_.handle; rr.indexBytes=indices_.bytes;
    rr.data=pose.handle; rr.dataBytes=pose.bytes;
    rr.offsets[PxRigidDynamicGPUAPIReadType::eGLOBAL_POSE]=transforms_;
    rr.offsets[PxRigidDynamicGPUAPIReadType::eLINEAR_VELOCITY]=velocities_;
    rr.offsets[PxRigidDynamicGPUAPIReadType::eANGULAR_VELOCITY]=angular_;
    rr.statusOffset=offsetof(Poses,status);
    PxVulkanContactRead cr;
    cr.data=contacts_.handle; cr.dataBytes=contacts_.bytes;
    cr.maxPairs=maxPairs;
    PxVulkanD6Read joints;
    if (jointPending_) joints=jointQuery(jointStart_,jointCount_);
    PxVulkanSceneReadSubmission sub;
    sub.contacts=&cr;
    sub.waits=loadsPending_ ? &loadReady_ : nullptr;
    sub.waitCount=loadsPending_ ? 1u : 0u;
    sub.joints=jointPending_ ? &joints : nullptr;
    readBatch(scene,slot,rr,sub,snapshot);
    const auto consume=profile_ ? Clock::now() : Clock::time_point{};
    if (profile_) {
        // Blocking SDK call. It does not expose separate submit/wait times.
        out.waitMs=std::chrono::duration<double,std::milli>(consume-before).count();
        auto& t=*timings_;
        t.waitMs+=out.waitMs;
        ++t.hostWaits;
        t.poseBytes=rr.count*(sizeof(PxTransform)+2*sizeof(PxVec3))+sizeof(uint32_t);
        t.hostBytes+=sizeof(Poses)+sizeof(ContactReport)+(loadsPending_?sizeof(uint32_t):0);
    }
    if (loadsPending_) consumeLoadStatus();
    if (jointPending_) {
        jointPending_=false;
        require(!*static_cast<const uint32_t*>(jointResults_.host),"invalid Direct joint reports");
    }
    std::memcpy(&out.contacts,summary_.host,sizeof(out.contacts));
    std::memcpy(&out.poses,pose.host,sizeof(out.poses));
    require(out.poses.status==0,"Direct pose snapshot contains an invalid body index or non-finite data");
    if (profile_) {
        auto& t=*timings_;
        t.contactBytes=out.contacts.bytes;
        t.consumeMs=std::chrono::duration<double,std::milli>(Clock::now()-consume).count();
        if (timerPool_) readTimes(true,snapshot!=VK_NULL_HANDLE);
    }
    return out;
}

VkResult PhysicsBuffers::retire() noexcept {
    // A failed final batch may leave earlier SDK work in flight. Attach
    // a fence to that queue prefix unless its original fence was submitted.
    // Only the submit enters PxVulkanDeviceOwner. Never hold it for a wait.
    if(pending_){
        if(!fenceSubmitted_){
            auto status=vkResetFences(device_,1,&fence_);
            if(status!=VK_SUCCESS)return status;
            const VkSubmitInfo marker{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            status=PxSubmitVulkan(*context_,marker,fence_);
            if(status!=VK_SUCCESS)return status;
            fenceSubmitted_=true;
        }
        const auto status=vkWaitForFences(device_,1,&fence_,VK_TRUE,UINT64_MAX);
        if(status!=VK_SUCCESS)return status;
        fenceSubmitted_=pending_=false;
        completed_=latest_.value;
    }
    if(completed_<latest_.value){
        const auto status=latest_.wait(device_,UINT64_MAX);
        if(status!=VK_SUCCESS)return status;
        completed_=latest_.value;
    }
    return VK_SUCCESS;
}

// Physics::Impl only destroys these resources after direct confirmation or
// after device-owner retirement. No queue-wide fallback is safe here.
PhysicsBuffers::~PhysicsBuffers() {
    if(commandPool_) {
        if(reuse_.active()) {
            auto freeCommand=[&](VkCommandBuffer cmd) {
                if(cmd)vkFreeCommandBuffers(device_,commandPool_,1,&cmd);
            };
            for(auto cmd:commands_)freeCommand(cmd);
            for(auto& v:visual_)freeCommand(v.prefix);
            for(auto& r:refresh_)freeCommand(r.command);
            freeCommand(beginReadTimer_);
            freeCommand(endRigidTimer_);
            freeCommand(endSnapshotTimer_);
        }
        reuse_.releasePool(SceneReuse::Role::Publication,commandPool_);
    }
    if (timerPool_) vkDestroyQueryPool(device_,timerPool_,nullptr);
    if (descriptorPool_) vkDestroyDescriptorPool(device_,descriptorPool_,nullptr);
    if (loadReady_) vkDestroySemaphore(device_,loadReady_,nullptr);
    if (latest_.timeline) vkDestroySemaphore(device_,latest_.timeline,nullptr);
    if (fence_) vkDestroyFence(device_,fence_,nullptr);
    for (auto& v:visual_) {
        release(v.pose);
    }
    release(jointIds_); release(jointResults_);
    release(requestedBody_);
    for (auto& b:poses_) release(b);
    release(indices_); release(contacts_); release(summary_);
    release(loadIds_); release(loads_);
}

} // namespace studio::physics_detail
