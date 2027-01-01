#include "Dynamics.hpp"

#include <extensions/PxRigidActorExt.h>
#include <extensions/PxRigidBodyExt.h>
#include <extensions/PxDefaultSimulationFilterShader.h>
#include <algorithm>
#include <cmath>
#include <numbers>
#include <stdexcept>
#include <string>

namespace studio::physics_detail {
using namespace physx;

namespace {
constexpr PxU32 driverTag=0x46454d31u,rimTag=0x46454d32u;
constexpr uint32_t columns=13,rows=11;
constexpr float spacing=0.020f;
constexpr float fluidPitch=0.0135f,fluidRadius=fluidPitch*.5f;
constexpr uint32_t sides=12;
constexpr float cupRadius=.075f;
constexpr float innerBottom=.022f,top=.160f;

void require(bool ok,const char* msg) {
    if (!ok) throw std::runtime_error(msg);
}
void vkCheck(VkResult result,const char* action) {
    if (result!=VK_SUCCESS) throw std::runtime_error(std::string(action)+" failed (VkResult "+
                                                    std::to_string(static_cast<int>(result))+")");
}
template<typename T> void drop(T*& p) {
    if (p) {p->release();p=nullptr;}
}
} // namespace

void Dynamics::buildPad(const PhysicsConfig& cfg) {
    std::vector<PxVec3> vertices;
    std::vector<PxU32> triangles;
    std::vector<PxVec4> position,velocity,rest;
    const PxVec3 center(cfg.padCenter.x,cfg.tableTop+.065f,cfg.padCenter.y);
    for (PxU32 z=0;z<rows;z++) {
        for (PxU32 x=0;x<columns;x++) {
            const PxVec3 r((float(x)-.5f*(columns-1))*spacing,0,(float(z)-.5f*(rows-1))*spacing);
            const bool pinned=x==0 || z==0 || x==columns-1 || z==rows-1;
            vertices.push_back(center+r);
            position.emplace_back(center+r,pinned ? 0.f : (nativeContacts ? 400.f : 1500.f));
            velocity.emplace_back(0.f);
            // SurfaceTopology::cook constructs the membrane metric from the
            // cooked points. Match the uploaded rest positions to that metric.
            rest.emplace_back(vertices.back(),0.f);
            if (x+1<columns && z+1<rows) {
                const auto k=z*columns+x;
                triangles.insert(triangles.end(),{k,k+columns,k+1,k+1,k+columns,k+columns+1});
            }
        }
    }
    PxTriangleMeshDesc meshDesc;
    meshDesc.points.data=vertices.data();
    meshDesc.points.count=static_cast<PxU32>(vertices.size());
    meshDesc.points.stride=sizeof(PxVec3);
    meshDesc.triangles.data=triangles.data();
    meshDesc.triangles.count=static_cast<PxU32>(triangles.size()/3);
    meshDesc.triangles.stride=3*sizeof(PxU32);
    PxCookingParams params(sdk_.getTolerancesScale());
    params.buildGPUData=true;
    params.meshPreprocessParams|=PxMeshPreprocessingFlag::eENABLE_VERT_MAPPING;
    auto* mesh=PxCreateTriangleMesh(params,meshDesc,sdk_.getPhysicsInsertionCallback());
    require(mesh!=nullptr,"FEM membrane mesh cook failed");
    auto* mat=sdk_.createDeformableSurfaceMaterial(80000.f,.26f,.24f,.003f,.0001f,.06f,0.f);
    auto* shape=mat ? sdk_.createShape(PxTriangleMeshGeometry(mesh),&mat,1,true,
                                PxShapeFlag::eSIMULATION_SHAPE|PxShapeFlag::eSCENE_QUERY_SHAPE) : nullptr;
    drop(mesh); drop(mat);
    require(shape!=nullptr,"FEM membrane shape unavailable");
    surface_=PxCreateVulkanDeformableSurface(sdk_,context_);
    const bool attach=surface_ && surface_->attachShape(*shape);
    drop(shape);
    require(attach && scene_.addActor(*surface_),"FEM membrane attachment rejected");
    surface_->getShape()->setContactOffset(.006f);
    // A heavier, damped pad avoids chatter under a steady load when
    // the FEM constraints and the sprung backing both transfer impulses.
    surface_->getShape()->setRestOffset(nativeContacts ? .0003f : .001f);
    surface_->setLinearDamping(nativeContacts ? 10.f : 4.f);
    surface_->setMaxLinearVelocity(1.8f);
    surface_->setDeformableBodyFlag(PxDeformableBodyFlag::eDISABLE_SELF_COLLISION,true);
    surface_->setSolverIterationCounts(5,1);
    surface_->setNbCollisionSubsteps(1);
    surface_->setNbCollisionPairUpdatesPerTimestep(1);
    PxVulkanSurfaceHostData initial{position.data(),velocity.data(),rest.data(),columns*rows};
    require(PxUploadVulkanSurfaceData(*surface_,initial,PxDeformableSurfaceDataFlag::eALL),
            "FEM initial conditions rejected");
}

// The pinned frame and the safety plate support rigid actors independently.
// With legacy SDKs only the FEM solver uses kinematic copies of those actors.
PxFilterFlags Dynamics::padFilter(PxFilterObjectAttributes a,PxFilterData d,
                                  PxFilterObjectAttributes b,PxFilterData e,
                                  PxPairFlags& pairs,const void* block,PxU32 bytes) {
    const auto ka=PxGetFilterObjectType(a),kb=PxGetFilterObjectType(b);
    const bool membrane=ka==PxFilterObjectType::eDEFORMABLE_SURFACE || kb==PxFilterObjectType::eDEFORMABLE_SURFACE;
    const bool driver=d.word1==driverTag || e.word1==driverTag;
    if (driver && !membrane) return PxFilterFlag::eKILL;
    if (membrane && (d.word1==rimTag || e.word1==rimTag)) return PxFilterFlag::eKILL;
    if (!nativeContacts && membrane && !driver &&
        (ka==PxFilterObjectType::eRIGID_DYNAMIC || kb==PxFilterObjectType::eRIGID_DYNAMIC))
        return PxFilterFlag::eKILL;
    return PxDefaultSimulationFilterShader(a,d,b,e,pairs,block,bytes);
}

void Dynamics::buildPadSupport(const PhysicsConfig& cfg,PxMaterial& mat) {
    support_=sdk_.createRigidStatic(PxTransform(cfg.padCenter.x,cfg.tableTop,cfg.padCenter.y));
    require(support_!=nullptr,"FEM pad frame creation failed");
    auto box=[&](PxVec3 center,PxVec3 half,bool rim) {
        auto* part=PxRigidActorExt::createExclusiveShape(*support_,PxBoxGeometry(half),mat);
        require(part!=nullptr,"FEM pad frame shape creation failed");
        part->setLocalPose(PxTransform(center));
        part->setContactOffset(.002f);
        // The pinned perimeter already provides the FEM boundary condition.
        if (rim) part->setSimulationFilterData(PxFilterData(0,rimTag,0,0));
    };
    box({0,.004f,0},{.12f,.004f,.10f},false);
    for (float sign:{-1.f,1.f}) {
        box({sign*.124f,.0325f,0},{.004f,.0325f,.108f},true);
        box({0,.0325f,sign*.104f},{.120f,.0325f,.004f},true);
    }
    require(scene_.addActor(*support_),"FEM pad support insertion failed");

    // The sprung support catches thin, fast objects which can traverse a
    // discrete cloth triangle. Normal pressure is handled by the membrane.
    // Keep the unloaded face at 43 mm. With two-way contact the deeper
    // plate limits compression before a sustained push can excite the pad.
    constexpr float halfHeight=nativeContacts ? .012f : .005f;
    const PxTransform rest(cfg.padCenter.x,cfg.tableTop+.043f-halfHeight,cfg.padCenter.y);
    backing_=sdk_.createRigidDynamic(rest);
    require(backing_!=nullptr,"Cannot create compliant support");
    auto* cushion=PxRigidActorExt::createExclusiveShape(*backing_,PxBoxGeometry(.116f,halfHeight,.096f),mat);
    require(cushion!=nullptr,"Cannot create cushion support surface");
    cushion->setContactOffset(.002f);
    cushion->setSimulationFilterData(PxFilterData(0,rimTag,0,0));
    backing_->setActorFlag(PxActorFlag::eDISABLE_GRAVITY,true);
    backing_->setRigidBodyFlag(PxRigidBodyFlag::eENABLE_SPECULATIVE_CCD,true);
    backing_->setSolverIterationCounts(8,2);
    require(PxRigidBodyExt::setMassAndUpdateInertia(*backing_,.08f) && scene_.addActor(*backing_),
            "Cannot bind cushion mass");
    spring_=PxD6JointCreate(sdk_,nullptr,rest,backing_,PxTransform(PxIdentity));
    require(spring_ && spring_->getConstraint()->getScene()==&scene_,"Cannot bind cushion spring");
    spring_->setMotion(PxD6Axis::eY,PxD6Motion::eLIMITED);
    spring_->setLinearLimit(PxD6Axis::eY,PxJointLinearLimitPair(sdk_.getTolerancesScale(),-.024f,.002f));
    spring_->setConstraintFlag(PxConstraintFlag::eDRIVE_LIMITS_ARE_FORCES,true);
    spring_->setDrive(PxD6Drive::eY,PxD6JointDrive(125.f,7.f,80.f,false));

    if constexpr (nativeContacts) return;
    auto add=[&](PxRigidDynamic*& out,const PxTransform& pose,const PxGeometry& geometry) {
        out=sdk_.createRigidDynamic(pose);
        require(out!=nullptr,"FEM collision driver creation failed");
        out->setRigidBodyFlag(PxRigidBodyFlag::eKINEMATIC,true);
        auto* s=PxRigidActorExt::createExclusiveShape(*out,geometry,mat,PxShapeFlag::eSIMULATION_SHAPE);
        require(s!=nullptr,"FEM collision geometry unavailable");
        s->setSimulationFilterData(PxFilterData(0,driverTag,0,0));
        s->setContactOffset(.003f);
        require(scene_.addActor(*out),"FEM collision driver insertion failed");
    };
    auto v=[](glm::vec3 p) {return PxVec3(p.x,p.y,p.z);};
    if (cfg.enableHand) add(padHand_,PxTransform(v(cfg.handStart)),PxSphereGeometry(cfg.handRadius));
    if (cfg.enableProp) add(padProp_,PxTransform(v(cfg.propStart)),PxSphereGeometry(cfg.propRadius));
    for (const auto& b:cfg.bodies) {
        if (b.mass==0.f) continue;
        auto& driver=drivers_.emplace_back(nullptr);
        auto q=b.rotation;
        const PxTransform pose(v(b.position),PxQuat(q.x,q.y,q.z,q.w).getNormalized());
        if (b.shape==BodyShape::Box) add(driver,pose,PxBoxGeometry(v(b.halfExtents)));
        else add(driver,pose,PxSphereGeometry(b.radius));
    }
}

void Dynamics::setDrivers(const PxVec3& hand,const PxVec3& prop) {
    if (!surface_) return;
    // Feed the last solved positions, never the unconstrained user target.
    if (padHand_) padHand_->setKinematicTarget(PxTransform(hand));
    if (padProp_) padProp_->setKinematicTarget(PxTransform(prop));
}

void Dynamics::setDriver(uint32_t index,const PxTransform& pose) {
    drivers_.at(index)->setKinematicTarget(pose);
}

void Dynamics::buildFluid(const PhysicsConfig& cfg,PxMaterial& wallMaterial) {
    const float tableTop=cfg.tableTop,cupX=cfg.fluidCenter.x,cupZ=cfg.fluidCenter.y;
    // A real, open twelve-sided cup. Each wall's inner plane is cupRadius
    // away from the centre. Extend the boxes tangentially to seal the corners.
    vessel_=sdk_.createRigidStatic(PxTransform(cupX,tableTop,cupZ));
    require(vessel_!=nullptr,"PBD vessel creation failed");
    auto box=[&](const PxTransform& local,const PxVec3& half) {
        auto* shape=PxRigidActorExt::createExclusiveShape(*vessel_,PxBoxGeometry(half),wallMaterial);
        require(shape!=nullptr,"PBD vessel collider unavailable");
        shape->setLocalPose(local);
        shape->setContactOffset(.002f);
    };
    constexpr float thickness=.0045f;
    constexpr float pi=std::numbers::pi_v<float>;
    const float tangent=(cupRadius+2.f*thickness)*std::tan(pi/sides);
    box(PxTransform(0,innerBottom*.5f,0),{.080f,innerBottom*.5f,.080f});
    for (uint32_t i=0;i<sides;i++) {
        const PxQuat q(i*(2*pi/sides),PxVec3(0,1,0));
        box(PxTransform(q.rotate({cupRadius+thickness,top*.5f,0.f}),q),
            {thickness,top*.5f,tangent});
    }
    require(scene_.addActor(*vessel_),"PBD vessel insertion failed");

    liquid_=PxCreateVulkanPBDParticleSystem(sdk_,context_,96);
    fluidMat_=sdk_.createPBDMaterial(.05f,.055f,0,.002f,.5f,.002f,.008f,0,0);
    require(liquid_ && fluidMat_,"PBD fluid system unavailable");
    liquid_->setContactOffset(fluidRadius*1.55f);
    liquid_->setRestOffset(fluidRadius);
    liquid_->setParticleContactOffset(fluidRadius*1.40f/.6f);
    liquid_->setSolidRestOffset(fluidRadius);
    liquid_->setFluidRestOffset(fluidRadius*1.40f);
    liquid_->setSolverIterationCounts(4,1);
    liquid_->setMaxLinearVelocity(.92f);
    require(scene_.addActor(*liquid_),"PBD fluid scene insertion failed");
    const auto flags=PxParticlePhaseFlags(PxParticlePhaseFlag::eParticlePhaseFluid)|
                     PxParticlePhaseFlag::eParticlePhaseSelfCollide;
    const PxU32 group=liquid_->createPhase(fluidMat_,flags);
    std::vector<PxVec4> position,velocity;
    std::vector<PxU32> phase;
    constexpr float invMass=1.f/(1000.f*fluidPitch*fluidPitch*fluidPitch);
    for (int y=0;y<6;y++) for (int z=-4;z<=4;z++) for (int x=-4;x<=4;x++) {
        if (x*x+z*z>22) continue;
        position.emplace_back(cupX+x*fluidPitch,tableTop+innerBottom+(float(y)+.75f)*fluidPitch,
                              cupZ+z*fluidPitch,invMass);
        velocity.emplace_back(.13f,0.f,0.f,0.f);
        phase.push_back(group);
    }
    fluidCount_=static_cast<uint32_t>(position.size());
    particles_=PxCreateVulkanParticleBuffer(sdk_,fluidCount_,context_);
    require(particles_!=nullptr,"PBD buffer allocation failed");
    upload(position,velocity,phase);
    particles_->setNbActiveParticles(fluidCount_);
    particles_->raiseFlags(PxParticleBufferFlag::eALL);
    liquid_->addParticleBuffer(particles_);
}

void Dynamics::upload(const std::vector<PxVec4>& pos,const std::vector<PxVec4>& vel,
                      const std::vector<PxU32>& phase) {
    auto views=particles_->getVulkanViews();
    VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    alloc.commandPool=commands_; alloc.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY; alloc.commandBufferCount=1;
    VkCommandBuffer cmd{};
    vkCheck(vkAllocateCommandBuffers(device_.device,&alloc,&cmd),"allocate PBD upload");
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkCheck(vkBeginCommandBuffer(cmd,&bi),"begin PBD upload");
    require(pos.size()*sizeof(PxVec4)<=65536,"PBD upload exceeds single-update budget");
    vkCmdUpdateBuffer(cmd,views.positionInvMass,0,pos.size()*sizeof(PxVec4),pos.data());
    vkCmdUpdateBuffer(cmd,views.velocity,0,vel.size()*sizeof(PxVec4),vel.data());
    vkCmdUpdateBuffer(cmd,views.phase,0,phase.size()*sizeof(PxU32),phase.data());
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    barrier.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         0,1,&barrier,0,nullptr,0,nullptr);
    vkCheck(vkEndCommandBuffer(cmd),"end PBD upload");
    VkFence fence{};
    VkFenceCreateInfo fc{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    vkCheck(vkCreateFence(device_.device,&fc,nullptr,&fence),"PBD upload fence");
    VkSubmitInfo sub{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    sub.commandBufferCount=1; sub.pCommandBuffers=&cmd;
    const auto status=PxSubmitVulkan(context_,sub,fence);
    if(status==VK_SUCCESS){
        uploadStatus_=vkWaitForFences(device_.device,1,&fence,VK_TRUE,UINT64_MAX);
    }else if(status==VK_ERROR_DEVICE_LOST){
        uploadStatus_=status;
    }
    // A failed wait says nothing about the lifetime of this command pool or
    // the particle buffers. Keep the world and its fence for device retirement.
    if(uploadStatus_!=VK_SUCCESS)uploadFence_=fence;
    else vkDestroyFence(device_.device,fence,nullptr);
    vkCheck(status,"submit PBD upload");
    vkCheck(uploadStatus_,"wait for PBD upload");
    vkFreeCommandBuffers(device_.device,commands_,1,&cmd);
}

void Dynamics::allocate(Allocation& a,VkDeviceSize size) {
    VkBufferCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    ci.usage=dynamicsBufferUsage;
    ci.size=size;
    ci.sharingMode=VK_SHARING_MODE_EXCLUSIVE;
    VkBuffer buffer{};
    vkCheck(vkCreateBuffer(device_.device,&ci,nullptr,&buffer),"create surface snapshot");
    a.buffer=buffer;
    const auto needs=reuse_.requirements(buffer);
    const auto& req=needs.memory;
    VkPhysicalDeviceMemoryProperties props{};
    vkGetPhysicalDeviceMemoryProperties(device_.physicalDevice,&props);
    uint32_t index=0;
    for (;index<props.memoryTypeCount;index++) {
        if ((req.memoryTypeBits&(1u<<index)) &&
            (props.memoryTypes[index].propertyFlags&VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) break;
    }
    require(index<props.memoryTypeCount,"No device memory for surface snapshot");
    vkCheck(reuse_.bind(a.buffer,needs,index,a),"bind surface snapshot");
}

void Dynamics::build(const PhysicsConfig& cfg,PxMaterial& walls) {
    VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool.flags=VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool.queueFamilyIndex=device_.queueFamily;
    vkCheck(reuse_.makePool(SceneReuse::Role::Dynamics,pool,commands_),"allocate dynamics transfer pool");
    if (cfg.enablePad) {
        buildPad(cfg);
        buildPadSupport(cfg,walls);
    }
    if (cfg.enableFluid) buildFluid(cfg,walls);
    frames_.resize(cfg.frameSlots);
    for (auto& f:frames_) {
        if (surface_) {
            constexpr auto bytes=columns*rows*sizeof(PxVec4);
            allocate(f.pad,bytes);
            f.view.pad={f.pad.buffer,0,bytes};
            f.view.padColumns=columns; f.view.padRows=rows;
        }
        if (liquid_) {
            const auto bytes=fluidCount_*sizeof(PxVec4);
            allocate(f.fluid,bytes);
            f.view.fluid={f.fluid.buffer,0,bytes};
            f.view.fluidCount=fluidCount_; f.view.fluidRadius=fluidRadius;
        }
        VkCommandBufferAllocateInfo ci{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ci.commandPool=commands_; ci.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY; ci.commandBufferCount=1;
        vkCheck(vkAllocateCommandBuffers(device_.device,&ci,&f.copy),"allocate dynamics copy");
    }
}
void Dynamics::finishSolve() {
    if (liquid_) scene_.fetchResultsParticleSystem();
}

VkCommandBuffer Dynamics::prepareSnapshot(uint32_t slot) {
    auto& f=frames_.at(slot);
    VkDescriptorBufferInfo pad{};
    VkBuffer liquid{};
    if (surface_) {
        require(PxGetVulkanSurfaceBuffer(*surface_,PxDeformableSurfaceDataFlag::ePOSITION_INVMASS,pad) &&
                pad.buffer && pad.range>=f.view.pad.range,"Invalid published FEM range");
    }
    if (particles_) {
        liquid=particles_->getVulkanViews().positionInvMass;
        require(liquid && particles_->getNbActiveParticles()==fluidCount_,"Unexpected PBD count or buffer");
    }
    if (f.sourceFluid==liquid && f.sourcePad.buffer==pad.buffer && f.sourcePad.offset==pad.offset) return f.copy;
    vkCheck(vkResetCommandBuffer(f.copy,0),"reset dynamics copy");
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    vkCheck(vkBeginCommandBuffer(f.copy,&bi),"begin dynamics copy");
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    barrier.srcAccessMask=VK_ACCESS_MEMORY_WRITE_BIT;
    barrier.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT|VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(f.copy,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0,1,&barrier,0,nullptr,0,nullptr);
    if (surface_) {
        VkBufferCopy copy{pad.offset,0,f.view.pad.range};
        vkCmdCopyBuffer(f.copy,pad.buffer,f.pad.buffer,1,&copy);
    }
    if (liquid) {
        VkBufferCopy copy{0,0,f.view.fluid.range};
        vkCmdCopyBuffer(f.copy,liquid,f.fluid.buffer,1,&copy);
    }
    vkCheck(vkEndCommandBuffer(f.copy),"end dynamics copy");
    f.sourceFluid=liquid; f.sourcePad=pad;
    return f.copy;
}
void Dynamics::release(Allocation& a) {
    if (a.buffer) vkDestroyBuffer(device_.device,a.buffer,nullptr);
    if (a.memory) reuse_.release(a);
    a={};
}
Dynamics::~Dynamics() {
    if(uploadFence_)vkDestroyFence(device_.device,uploadFence_,nullptr);
    if(commands_) {
        if(reuse_.active())for(auto& f:frames_)
            if(f.copy)vkFreeCommandBuffers(device_.device,commands_,1,&f.copy);
        reuse_.releasePool(SceneReuse::Role::Dynamics,commands_);
    }
    for (auto& f:frames_) {release(f.pad); release(f.fluid);}
    drop(surface_); drop(padHand_); drop(padProp_);
    drop(spring_); drop(backing_); drop(support_);
    for (auto* driver:drivers_) drop(driver);
    drop(liquid_); drop(particles_); drop(fluidMat_); drop(vessel_);
}

} // namespace studio::physics_detail
