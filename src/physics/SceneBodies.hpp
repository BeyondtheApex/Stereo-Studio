#pragma once
#include "PhysicsBuffers.hpp"
#include <unordered_map>

namespace studio::physics_detail {

class Dynamics;

struct Grasp {
    physx::PxRigidDynamic* body{};
    physx::PxTransform pose{physx::PxIdentity};
    uint32_t id = noBody;
};

struct ReachScene {
    physx::PxVec3 hand;
    float handRadius{};
    physx::PxRigidDynamic* prop{};
    physx::PxTransform propPose{physx::PxIdentity};
    float propRadius{};
    std::array<const physx::PxRigidStatic*,4> fixed{};
};

// All body IDs are scene-local. Raw actor pointers are used only to match
// the active generation of the SDK contact stream, never as script handles.
class SceneBodies final {
public:
    static void validate(const PhysicsConfig&);
    void build(const PhysicsConfig&,physx::PxPhysics&,physx::PxScene&,physx::PxMaterial&);
    void clear();
    std::vector<uint32_t> indices(bool direct) const;
    std::span<const physx::PxTransform> cpuTransforms();
    std::optional<uint32_t> dynamicIndex(uint32_t id) const;
    std::optional<SolvedBody> state(uint32_t id,const PhysicsBuffers* direct,uint32_t slot) const;
    uint32_t contactId(uint64_t key) const;
    Grasp nearest(const ReachScene&,const PhysicsBuffers* direct,uint32_t slot) const;
    bool applyLoads(std::span<const BodyLoad>,physx::PxRigidDynamic* prop,
                    physx::PxScene&,PhysicsBuffers* direct);
    bool prepareColliders(std::span<const ColliderSize>);
    void applyColliders(std::span<const ColliderSize>);
    bool prepareDrives(std::span<const BodyDrive>,bool enableProp);
    bool drivesActive() const {return !activeDrives_.empty();}
    void applyDrives(physx::PxPhysics&,physx::PxRigidDynamic* prop,std::span<const BodyDrive>,bool reports);
    uint32_t dynamicCount() const {return uint32_t(dynamic_.size());}
    physx::PxD6Joint* driveAt(uint32_t directIndex) const;
    void syncPad(Dynamics&,const PhysicsBuffers&,uint32_t slot,float lead) const;

private:
    struct Entry {
        const SceneBody* def{};
        physx::PxRigidActor* actor{};
        physx::PxShape* shape{};
        uint64_t colliderBatch{};
        physx::PxRigidDynamic* dynamic{};
        uint32_t index = noBody;
    };
    static SolvedBody sample(const Entry&,const PhysicsBuffers* direct,uint32_t slot);

    std::vector<Entry> entries_;
    std::vector<Entry*> dynamic_;
    std::unordered_map<uint32_t,Entry*> byId_;
    std::unordered_map<uint64_t,uint32_t> contacts_;
    std::vector<physx::PxTransform> cpu_;
    std::vector<uint32_t> loadIndex_;
    std::vector<DeviceLoad> loads_;
    std::vector<physx::PxRigidDynamic*> targets_;

    // Allocated only when an authored drive is first used. The last
    // slot refers to the built-in prop. Inactive slots hold no SDK object.
    struct DriveSlot {
        physx::PxD6Joint* joint{};
        uint64_t seen{};
        physx::PxQuat previous{physx::PxIdentity};
        float frequency{}, damping{}, force{}, torque{};
    };
    std::vector<DriveSlot> drives_;
    std::vector<uint32_t> pendingDrives_,activeDrives_;
    uint64_t driveBatch_{},colliderBatch_{};
};
} // namespace studio::physics_detail
