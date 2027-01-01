#pragma once
#include "physics/Physics.hpp"
#include <PxPhysicsAPI.h>
#include <PxVulkanDeformableSurface.h>
#include <PxVulkanDevice.h>
#include <PxVulkanParticleBuffer.h>
#include "physics/SceneReuse.hpp"
#include <vector>

namespace studio::physics_detail {

// Scene-owned simulation buffers are not valid reader slots. At each publish
// copy their contents to app-owned device memory before the next solve.
class Dynamics {
public:
    Dynamics(physx::PxPhysics& sdk, physx::PxScene& scene, physx::PxVulkanContext& context,SceneReuse& reuse)
        :sdk_(sdk),scene_(scene),context_(context),device_(physx::PxGetVulkanDevice(context)),reuse_(reuse) {}
    ~Dynamics();
    Dynamics(const Dynamics&)=delete;
    Dynamics& operator=(const Dynamics&)=delete;

    void build(const PhysicsConfig&,physx::PxMaterial& wallMaterial);
    static physx::PxFilterFlags padFilter(physx::PxFilterObjectAttributes,physx::PxFilterData,
                                          physx::PxFilterObjectAttributes,physx::PxFilterData,
                                          physx::PxPairFlags&,const void*,physx::PxU32);
#ifdef STUDIO_NATIVE_FEM_CONTACTS
    static constexpr bool nativeContacts=true;
#else
    static constexpr bool nativeContacts=false;
#endif
    void setDrivers(const physx::PxVec3& hand,const physx::PxVec3& prop);
    void setDriver(uint32_t index,const physx::PxTransform&);
    const physx::PxRigidStatic* support() const {return support_;}
    const physx::PxRigidStatic* vessel() const {return vessel_;}
    // Construction can fail before the regular publication slots exist.
    VkResult uploadStatus() const noexcept {return uploadStatus_;}
    void finishSolve();
    VkCommandBuffer prepareSnapshot(uint32_t slot);
    uint64_t localSize() const {
        uint64_t bytes{};
        for(const auto& f:frames_)bytes+=f.pad.allocation+f.fluid.allocation;
        return bytes;
    }
    DynamicsState state(uint32_t slot) const {return frames_.at(slot).view;}

private:
    struct Allocation : SceneAllocation {
        VkBuffer buffer{};
    };
    struct Frame {
        DynamicsState view{};
        Allocation pad{},fluid{};
        VkCommandBuffer copy{};
        VkDescriptorBufferInfo sourcePad{};
        VkBuffer sourceFluid{};
    };

    void buildPad(const PhysicsConfig&);
    void buildPadSupport(const PhysicsConfig&,physx::PxMaterial&);
    void buildFluid(const PhysicsConfig&,physx::PxMaterial&);
    void allocate(Allocation&,VkDeviceSize size);
    void upload(const std::vector<physx::PxVec4>& position,const std::vector<physx::PxVec4>& velocity,
                const std::vector<physx::PxU32>& phase);
    void release(Allocation&);

    physx::PxPhysics& sdk_;
    physx::PxScene& scene_;
    physx::PxVulkanContext& context_;
    physx::PxVulkanDevice device_{};
    SceneReuse& reuse_;
    VkCommandPool commands_{};
    VkFence uploadFence_{};
    VkResult uploadStatus_{VK_SUCCESS};
    std::vector<Frame> frames_;
    physx::PxDeformableSurface* surface_{};
    physx::PxPBDParticleSystem* liquid_{};
    physx::PxVulkanParticleBuffer* particles_{};
    physx::PxPBDMaterial* fluidMat_{};
    physx::PxRigidStatic* support_{};
    physx::PxRigidDynamic* backing_{};
    physx::PxD6Joint* spring_{};
    physx::PxRigidDynamic *padHand_{},*padProp_{};
    std::vector<physx::PxRigidDynamic*> drivers_;
    physx::PxRigidStatic* vessel_{};
    uint32_t fluidCount_{};
};
} // namespace studio::physics_detail
