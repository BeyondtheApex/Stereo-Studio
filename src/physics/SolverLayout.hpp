#pragma once
#include "Physics.hpp"
#include <bit>
#include <type_traits>

// The ABI exposes only C records. Every packed batch has an independently
// checkable stride. A changed GLM alignment or enum width is a build error.
namespace studio::solver_detail {
template<class To,class From> To record(const From& value)noexcept{
    static_assert(std::is_standard_layout_v<From> && std::is_standard_layout_v<To>);
    static_assert(sizeof(To)==sizeof(From)&&alignof(To)==alignof(From));
    return std::bit_cast<To>(value);
}
#define LAYOUT(type,wire,first,last) \
    static_assert(std::is_trivially_copyable_v<type> && std::is_standard_layout_v<type> && \
        sizeof(type)==sizeof(wire)&&alignof(type)==alignof(wire)&& \
        offsetof(type,first)==offsetof(wire,first)&&offsetof(type,last)==offsetof(wire,last))
LAYOUT(SceneBody,StudioSolverBody,id,grabbable);
LAYOUT(BodyLoad,StudioSolverLoad,id,torque);
LAYOUT(ColliderSize,StudioSolverCollider,id,radius);
LAYOUT(BodyDrive,StudioSolverDrive,id,maxTorque);
LAYOUT(JointReaction,StudioSolverReaction,source,tick);
LAYOUT(RigidState,StudioSolverRigid,position,angularVelocity);
LAYOUT(PhysicsContacts,StudioSolverContacts,valid,sampled);
LAYOUT(PhysicsGpuPose,StudioSolverPose,buffer,bodyCount);
LAYOUT(DynamicsState,StudioSolverDynamics,pad,fluidRadius);
LAYOUT(PhysicsState,StudioSolverState,hand,topology);
LAYOUT(PhysicsInterval,StudioSolverInterval,beginTicks,endTicks);
LAYOUT(PhysicsStorage,StudioSolverStorage,sdkDevice,snapshotDevice);
LAYOUT(PhysicsPublishMetrics,StudioSolverProfile,path,sdkWaitMs);
LAYOUT(PhysicsMetrics,StudioSolverMetrics,steps,inputBytes);
#undef LAYOUT
static_assert(offsetof(PhysicsState,gpu)==offsetof(StudioSolverState,gpu));
static_assert(offsetof(PhysicsState,contacts)==offsetof(StudioSolverState,contacts));
static_assert(offsetof(PhysicsState,dynamics)==offsetof(StudioSolverState,dynamics));
static_assert(offsetof(PhysicsMetrics,publish)==offsetof(StudioSolverMetrics,publish));
static_assert(offsetof(JointReaction,force)==offsetof(StudioSolverReaction,force));
static_assert(offsetof(JointReaction,generation)==offsetof(StudioSolverReaction,generation));
static_assert(offsetof(SceneBody,rotation)==offsetof(StudioSolverBody,rotation));
static_assert(sizeof(glm::vec3)==sizeof(float)*3&&sizeof(glm::vec4)==sizeof(float)*4);
static_assert(uint32_t(BodyShape::Box)==STUDIO_SOLVER_BOX&&uint32_t(BodyShape::Sphere)==STUDIO_SOLVER_SPHERE&&
              uint32_t(JointSource::HandDrive)==STUDIO_SOLVER_HAND_DRIVE&&uint32_t(JointSource::Grip)==STUDIO_SOLVER_GRIP&&
              uint32_t(JointSource::BodyDrive)==STUDIO_SOLVER_BODY_DRIVE&&noBody==STUDIO_SOLVER_NO_BODY);
static_assert(uint32_t(PhysicsBackend::VulkanDirect)==STUDIO_SOLVER_DIRECT&&
              uint32_t(PhysicsBackend::Cpu)==STUDIO_SOLVER_CPU&&
              uint32_t(PhysicsOutput::Interactive)==STUDIO_SOLVER_INTERACTIVE&&
              uint32_t(PhysicsOutput::DeviceOnly)==STUDIO_SOLVER_DEVICE_ONLY&&
              uint32_t(PhysicsOutput::AdvanceOnly)==STUDIO_SOLVER_ADVANCE_ONLY);
} // namespace studio::solver_detail
