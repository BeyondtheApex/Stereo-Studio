#pragma once
#include "Physics.hpp"
#include "../../shaders/poseLayout.slangh"
#include <PxPhysicsAPI.h>
#include <PxVulkanDevice.h>
#include <PxVulkanDirectGPUAPI.h>
#include "SceneReuse.hpp"
#include "gpu/PipelineState.hpp"
#include <array>
#include <vector>

namespace studio::physics_detail {

struct Poses {
    physx::PxTransform bodies[2];
    uint32_t status{}, reserved{};
    physx::PxVec3 velocity[2], angular[2];
};
static_assert(sizeof(physx::PxTransform)==STUDIO_POSE_STRIDE &&
              offsetof(physx::PxTransform,q)==0 && offsetof(physx::PxTransform,p)==STUDIO_POSE_XYZ &&
              offsetof(Poses,status)==STUDIO_POSE_STATUS && offsetof(Poses,velocity)==STUDIO_POSE_VELOCITY &&
              sizeof(Poses)==STUDIO_POSE_EXTRA && sizeof(Poses::velocity)+sizeof(Poses::angular)==48);

struct ActorKeys {
    uint64_t hand{},prop{},table{};
    uint32_t capacity{},generation{};
};
static_assert(sizeof(ActorKeys)==32);

struct ContactReport {
    uint32_t status{},pairCount{},bytes{},decoded{},flags{};
    float tableImpulse{},propImpulse{};
    uint32_t generation{};
    float normalImpulse[3]{}, strongestImpulse{};
    uint64_t counterpart{}, reserved{};
};
static_assert(sizeof(ContactReport)==64 && offsetof(ContactReport,counterpart)==48);

struct SolvedBody {
    physx::PxTransform pose;
    physx::PxVec3 linear;
    physx::PxVec3 angular;
};
struct DeviceLoad {
    uint32_t node;
    physx::PxVec3 force, torque;
};

struct JointValue {
    physx::PxVec3 force,torque;
};

struct Readback {
    Poses poses{};
    ContactReport contacts{};
    PhysicsGpuPose gpu{};
    double submitMs{},waitMs{};
};

class PhysicsBuffers {
public:
    PhysicsBuffers(VkDevice device,SceneReuse& reuse):device_(device),reuse_(reuse),contactProgram_(device) {}
    bool reusable() const noexcept {return !pending_&&!loadsPending_&&!jointPending_;}
    VkResult retire() noexcept;
    ~PhysicsBuffers();
    uint64_t localSize() const {return localSize_;}
    uint64_t mappedSize() const {return mappedSize_;}
    PhysicsBuffers(const PhysicsBuffers&) = delete;
    PhysicsBuffers& operator=(const PhysicsBuffers&) = delete;

    void init(const StudioSolverDevice&, const PhysicsConfig&, physx::PxVulkanContext*,
              ActorKeys keys, uint32_t hand, uint32_t prop, std::span<const uint32_t> extras,
              PhysicsPublishMetrics* profile=nullptr);
    void acquireSlot(uint32_t slot);
    gpu::TimelinePoint ready(uint32_t slot) const noexcept {return refresh_[slot].ready;}
    PhysicsGpuPose deviceView(uint32_t slot);
    PhysicsGpuPose publishDevice(physx::PxScene&,uint32_t slot,VkCommandBuffer snapshot);
    PhysicsGpuPose readNamed(physx::PxScene&,uint32_t slot);
    SolvedBody readBody(physx::PxScene&,uint32_t index,uint64_t generation,uint64_t tick);
    uint64_t bodyReadbacks() const noexcept {return bodyReadbacks_;}
    uint32_t* jointIndices();
    void requestJoints(physx::PxScene&,uint32_t start,uint32_t count,bool merge);
    JointValue jointValue(uint32_t lane) const;
    Readback read(physx::PxScene&, uint32_t slot, uint32_t maxPairs, VkCommandBuffer snapshot);
    void replicate(uint32_t source,uint32_t target,const DynamicsState& from,const DynamicsState& to,bool deviceOnly);
    void applyLoads(physx::PxScene&, std::span<const DeviceLoad>);
    void queueLoadStatus();
    void finishLoadStatus();
    SolvedBody extra(uint32_t slot, uint32_t index) const;
    PhysicsGpuPose uploadCpu(const Poses&, uint32_t slot, std::span<const physx::PxTransform>) const;
    PhysicsGpuPose view(uint32_t slot) const;
    std::span<const std::byte> mappedTransforms(uint32_t slot) const;
private:
    struct Buffer : SceneAllocation {
        VkBuffer handle{};
        void* host{};
        VkDeviceSize bytes{};
        bool local{};
    };
    void allocate(Buffer&, VkDeviceSize bytes, bool host, bool cached=false);
    void release(Buffer&);
    void initSummary(uint32_t family, ActorKeys keys);
    void readBatch(physx::PxScene&,uint32_t slot,const physx::PxVulkanRigidRead&,
                   physx::PxVulkanSceneReadSubmission&,VkCommandBuffer snapshot={},bool deviceOnly=false);
    void readTimes(bool summary,bool snapshot);

    VkDevice device_{};
    SceneReuse& reuse_;
    VkPhysicalDeviceMemoryProperties memory_{};
    uint64_t localSize_{},mappedSize_{};
    physx::PxVulkanContext* context_{};
    std::vector<Buffer> poses_;
    Buffer indices_,contacts_,summary_,loadIds_,loads_;
    uint32_t extraCount_{};
    VkDeviceSize transforms_{},velocities_{},angular_{};
    VkFence fence_{};
    VkQueryPool timerPool_{};
    VkCommandBuffer beginReadTimer_{},endRigidTimer_{},endSnapshotTimer_{};
    uint32_t timerBits_{};
    float timerPeriod_{};
    PhysicsPublishMetrics* timings_{};
    VkSemaphore loadReady_{};
    VkCommandPool commandPool_{};
    std::vector<VkCommandBuffer> commands_;
    struct Visual {
        Buffer pose{};
        VkCommandBuffer prefix{};
    };
    std::vector<Visual> visual_;
    Buffer requestedBody_{};
    // Allocated only on the first explicit query of a device-only step.
    struct SavedBody { uint64_t generation{},tick{}; SolvedBody value; };
    std::vector<SavedBody> saved_;
    uint64_t bodyReadbacks_{};
    Buffer jointIds_{},jointResults_{};
    uint32_t jointStart_{},jointCount_{};
    physx::PxVulkanD6Read jointQuery(uint32_t start,uint32_t count) const;
    bool jointPending_{};
    bool drawRigid_{};
    void consumeLoadStatus();
    void finishCopy(gpu::TimelinePoint);
    gpu::TimelinePoint submitPoint(std::span<const VkCommandBuffer>,VkSemaphore wait);
    gpu::TimelinePoint publish(uint32_t slot,std::span<const VkCommandBuffer>,VkSemaphore wait);
    gpu::TimelinePoint latest_{},loadPoint_{};
    uint64_t completed_{};
    bool synchronization2_{},calibratedTimestamps_{},crossQueue_{},traceCapabilities_{};
    struct Refresh {
        gpu::TimelinePoint ready{};
        VkCommandBuffer command{};
        uint32_t source{UINT32_MAX};
        bool deviceOnly{};
    };
    std::vector<Refresh> refresh_;
    gpu::PipelineState contactProgram_;
    VkDescriptorPool descriptorPool_{};
    bool pending_{},fenceSubmitted_{},loadsPending_{},profile_{};
};

} // namespace studio::physics_detail
