#include "PhysxSolver.hpp"
#include "SolverTime.hpp"
#include "PhysicsBuffers.hpp"
#include "JointReports.hpp"
#include "dynamics/Dynamics.hpp"
#include <extensions/PxDefaultCpuDispatcher.h>
#include <extensions/PxDefaultSimulationFilterShader.h>
#include <extensions/PxRigidActorExt.h>
#include <extensions/PxRigidBodyExt.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <future>
#include <limits>
#include <stdexcept>
#include <utility>

namespace studio {
using namespace physx;
using namespace physics_detail;
namespace {
using Clock=std::chrono::steady_clock;
double ms(Clock::duration t) {return std::chrono::duration<double,std::milli>(t).count();}
void require(bool success,const char* detail) {
    if (!success) throw std::runtime_error(detail);
}
template<class T> void drop(T*& p) {
    if (p) {p->release(); p=nullptr;}
}
glm::vec3 vec3(PxVec3 a) {return {a.x,a.y,a.z};}
PxVec3 px(glm::vec3 v) {return {v.x,v.y,v.z};}
PxTransform poseOf(const RigidState& state) {
    auto q=state.rotation;
    return PxTransform(px(state.position),PxQuat(q.x,q.y,q.z,q.w));
}
RigidState decode(const Poses& pair,unsigned i) {
    const auto& pose=pair.bodies[i];
    require(pose.isValid() && pair.velocity[i].isFinite() && pair.angular[i].isFinite(),
            "PhysX published a non-finite pose or velocity");
    return {vec3(pose.p),{pose.q.x,pose.q.y,pose.q.z,pose.q.w},vec3(pair.velocity[i]),vec3(pair.angular[i])};
}

struct DeviceOwner final:PxVulkanDeviceOwner {
    std::atomic<int32_t> refs{1};
    const StudioSolverDevice* host{};
    void acquireReference() override {++refs;}
    void release() override {--refs;}
    // The pinned SDK enters this guard once for every queue submission.
    // The mutex protects entered and ensures these intervals never overlap.
    bool profile{};
    std::atomic<uint64_t> submissions{};
    std::atomic<uint64_t> lockNs{},submitNs{};
    VkQueue traceQueue{};
    uint64_t serial{};
    Clock::time_point waiting{},entered{};
    void lockQueue() override {
        if (!profile && !traceQueue) {host->lock(host->token);return;}
        const auto before=Clock::now();
        host->lock(host->token);
        waiting=before;
        entered=Clock::now();
        if (!profile) return;
        lockNs.fetch_add(std::chrono::duration_cast<std::chrono::nanoseconds>(entered-before).count(),
                         std::memory_order_relaxed);
    }
    void unlockQueue() override {
        if (!profile && !traceQueue) {host->unlock(host->token);return;}
        const auto end=Clock::now();
        if (profile) {
            submitNs.fetch_add(std::chrono::duration_cast<std::chrono::nanoseconds>(end-entered).count(),
                               std::memory_order_relaxed);
            submissions.fetch_add(1,std::memory_order_relaxed);
        }
        if (!traceQueue) {host->unlock(host->token);return;}
        // One pinned SDK QueueGuard per call. Capture under ownership but
        // never format or write while either queue could be waiting on us.
        const auto id=++serial;
        const auto start=waiting,locked=entered;
        host->unlock(host->token);
        auto stamp=[](Clock::time_point t)->uint64_t{
            return std::chrono::duration_cast<std::chrono::nanoseconds>(t.time_since_epoch()).count();
        };
        std::printf("gpu_physics queue=%p owner=%p call=%llu begin_ns=%llu locked_ns=%llu end_ns=%llu\n",
                    static_cast<void*>(traceQueue),static_cast<void*>(this),id,stamp(start),stamp(locked),stamp(end));
    }
};
struct Diagnostics final:PxErrorCallback {
    std::atomic<uint64_t> errors{}, warnings{};
    void reportError(PxErrorCode::Enum e,const char* msg,const char* filename,int line) override {
        if (e==PxErrorCode::eDEBUG_INFO || e==PxErrorCode::eNO_ERROR) return;
        if (e==PxErrorCode::eDEBUG_WARNING || e==PxErrorCode::ePERF_WARNING) ++warnings;
        else ++errors;
        std::fprintf(stderr,"PhysX(%d) %s at %s:%d\n",static_cast<int>(e),msg,filename,line);
    }
};

// The CPU comparison uses the same actual PhysX solver ABI. Its contact-event
// callback is enabled only for CPU simulation; Direct uses the GPU stream.
PxFilterFlags cpuFilter(PxFilterObjectAttributes,PxFilterData,PxFilterObjectAttributes,PxFilterData,
                        PxPairFlags& flags,const void*,PxU32) {
    flags=PxPairFlag::eCONTACT_DEFAULT | PxPairFlag::eNOTIFY_CONTACT_POINTS |
          PxPairFlag::eNOTIFY_TOUCH_FOUND | PxPairFlag::eNOTIFY_TOUCH_PERSISTS;
    return PxFilterFlag::eDEFAULT;
}
struct CpuEvents final:PxSimulationEventCallback {
    ContactReport report{};
    const PxActor *hand{}, *prop{}, *table{};
    void onConstraintBreak(PxConstraintInfo*,PxU32) override {}
    void onWake(PxActor**,PxU32) override {}
    void onSleep(PxActor**,PxU32) override {}
    void onAdvance(const PxRigidBody*const*,const PxTransform*,const PxU32) override {}
    void onTrigger(PxTriggerPair*,PxU32) override {}
    void onContact(const PxContactPairHeader& h,const PxContactPair* pairs,PxU32 count) override {
        if (h.flags & (PxContactPairHeaderFlag::eREMOVED_ACTOR_0|PxContactPairHeaderFlag::eREMOVED_ACTOR_1)) return;
        auto matches=[&](const PxActor* a,const PxActor* b) {
            return (h.actors[0]==a && h.actors[1]==b) || (h.actors[1]==a && h.actors[0]==b);
        };
        bool ht=matches(hand,table),pt=matches(prop,table),hp=matches(hand,prop);
        for (PxU32 k=0;k<count;k++) {
            const auto& p=pairs[k];
            if (!p.contactCount) continue;
            ++report.pairCount;
            ++report.decoded;
            PxContactPairPoint points[8];
            const auto n=p.extractContacts(points,8);
            const bool hand0=h.actors[0]==hand;
            const bool hand1=h.actors[1]==hand;
            float total{};
            for (PxU32 j=0;j<n;j++) {
                const float impulse=points[j].impulse.magnitude();
                if (points[j].separation>0.001f && impulse<=1e-5f) continue;
                if (hand0 || hand1) {
                    const auto force=hand0 ? points[j].impulse : -points[j].impulse;
                    report.normalImpulse[0]+=force.x;
                    report.normalImpulse[1]+=force.y;
                    report.normalImpulse[2]+=force.z;
                    total+=impulse;
                }
                if (ht) {report.flags|=1; report.tableImpulse+=impulse;}
                if (pt) report.flags|=2;
                if (hp) {report.flags|=4; report.propImpulse+=impulse;}
            }
            if ((hand0 || hand1) && !ht && total>report.strongestImpulse) {
                report.strongestImpulse=total;
                report.counterpart=uint64_t(size_t(h.actors[hand0 ? 1 : 0]));
            }
        }
    }
};

struct Latch {
    bool ht{},pt{},hp{},rearm{};
    uint32_t missed{};
    static constexpr uint32_t timeout=4;

    PhysicsContacts filter(const ContactReport& r,uint32_t generation) {
        PhysicsContacts out{};
        out.status=r.status;
        if (r.generation!=generation) out.status|=1u<<29;
        out.valid=out.status==0;
        out.pairCount=r.pairCount; out.requiredBytes=r.bytes; out.decodedPairs=r.decoded;
        if (out.valid) {
            out.handTableImpulse=r.tableImpulse;
            out.handPropImpulse=r.propImpulse;
            out.handImpulse={r.normalImpulse[0],r.normalImpulse[1],r.normalImpulse[2]};
            const bool next=(r.flags&1)!=0;
            out.entered=next&&!ht;
            out.exited=!next&&ht;
            ht=next; pt=(r.flags&2)!=0; hp=(r.flags&4)!=0;
            missed=0;
        } else if (missed<timeout && ++missed==timeout) {
            out.cancelled=true;
            ht=pt=hp=false;
            rearm=true;
        }
        out.handTable=ht; out.propTable=pt; out.handProp=hp;
        return out;
    }
};

void validateConfig(const PhysicsConfig& c,const StudioSolverDevice& d) {
    SceneBodies::validate(c);
    require(c.frameSlots>=1 && c.frameSlots<=64,"Physics frame slots must be in [1,64]");
    require(c.fixedDt>=1.f/1000.f && c.fixedDt<=1.f/30.f,"Physics fixedDt must be in [1/1000,1/30]");
    require(c.handRadius>=0.01f && c.handRadius<=0.3f && c.propRadius>=0.01f && c.propRadius<=0.5f &&
            px(c.handStart).isFinite() && px(c.propStart).isFinite(),"Invalid interaction body geometry");
    require(c.tableHalfExtent.x>0 && c.tableHalfExtent.y>0 && c.tableTop>0 &&
            std::isfinite(c.tableCenter.x) && std::isfinite(c.tableCenter.y) &&
            std::isfinite(c.tableHalfExtent.x) && std::isfinite(c.tableHalfExtent.y) &&
            std::isfinite(c.tableTop),"Invalid physics table");
    require(!c.enablePad || (std::isfinite(c.padCenter.x) && std::isfinite(c.padCenter.y)),
            "Invalid membrane centre");
    require(!c.enableFluid || (std::isfinite(c.fluidCenter.x) && std::isfinite(c.fluidCenter.y)),
            "Invalid PBD vessel centre");
    require(!d.device || d.physicalDevice,"Physics device lacks physical device");
    require((!c.enablePad && !c.enableFluid) || c.backend==PhysicsBackend::VulkanDirect,
            "A deformable pad or PBD fluid requires the VulkanDirect backend");
    if (c.backend==PhysicsBackend::VulkanDirect) {
        require(d.status&&d.retiring&&d.reserve&&d.discard&&d.retain,"VulkanDirect requires a device owner for failed submissions");
        require(!d.consumer||d.consumer==d.queue||d.timelineSemaphore,
                "Cross-queue simulation publication requires an enabled timeline semaphore");
        require(!d.synchronization2||d.apiVersion>=VK_API_VERSION_1_3,
                "Core synchronization2 requires an instance API version of at least 1.3");
        require(d.instance && d.physicalDevice && d.device && d.queue && d.lock && d.unlock &&
                d.apiVersion>=VK_API_VERSION_1_2,"VulkanDirect requires shared Vulkan 1.2+ device, queue and mutex");
    }
}
} // namespace

struct PhysxContext::Runtime {
    Diagnostics diagnostics;
    PxDefaultAllocator allocator;
    PxFoundation* foundation{};
    PxPhysics* sdk{};
    ~Runtime(){drop(sdk);drop(foundation);}
};

PhysxContext::PhysxContext():runtime_(std::make_shared<Runtime>()) {
    auto& r=*runtime_;
    r.foundation=PxCreateFoundation(PX_PHYSICS_VERSION,r.allocator,r.diagnostics);
    require(r.foundation!=nullptr,"PhysX foundation initialization failed");
    r.sdk=PxCreatePhysics(PX_PHYSICS_VERSION,*r.foundation,PxTolerancesScale());
    require(r.sdk!=nullptr,"PhysX SDK initialization failed");
}

// Each independent scene has a separate dispatcher, compute context,
// commands and slots. No device identity is stored in the shared SDK.
struct PhysxSolver::Impl final {
    void* ticket{};
    VkResult retirement{VK_SUCCESS};
    std::shared_ptr<PhysxContext::Runtime> runtime;
    StudioSolverDevice device;
    SceneReuse reuse;
    bool ready{};
    PhysicsConfig cfg{};
    PhysicsState sample{};
    PhysicsMetrics stats{};
    uint64_t generation{},topology=1;
    uint32_t warmed{};
    DeviceOwner owner;
    PxPhysics* sdk{};
    PxDefaultCpuDispatcher* dispatcher{};
    PxVulkanContext* context{};
    PxScene* scene{};
    PxMaterial* material{};
    PxRigidStatic *table{}, *floor{};
    PxRigidDynamic *hand{}, *prop{};
    PxD6Joint* drive{};
    PxD6Joint* grip{};
    SceneBodies objects;
    CpuEvents cpuEvents{};
    Latch latch{};
    std::unique_ptr<Dynamics> dynamics;
    std::unique_ptr<PhysicsBuffers> gpu;
    std::unique_ptr<JointReports> reports;
    std::vector<uint64_t> slotTicks;
    uint32_t solvedSlot{};

    explicit Impl(const StudioSolverDevice& d):device(d),reuse(d.device) {
        if(d.reserve){
            ticket=d.reserve(d.token);
            if(!ticket)throw std::bad_alloc();
        }
        owner.host=&device;
        if(d.traceSubmissions)owner.traceQueue=d.queue;
    }
    static void releaseHeld(void* entry,VkResult completion) noexcept {
        // No further marker submission, fence wait or scene reuse here.
        if(completion==VK_ERROR_DEVICE_LOST)
            std::fputs("PhysX releasing failed world after device loss\n",stderr);
        delete static_cast<Impl*>(entry);
    }
    VkResult retire() noexcept {
        if(dynamics&&retirement==VK_SUCCESS)retirement=dynamics->uploadStatus();
        if(gpu&&retirement==VK_SUCCESS)retirement=gpu->retire();
        return retirement;
    }
    void requireHealthy() const {
        require(retirement==VK_SUCCESS&&(!device.status||device.status(device.token)==VK_SUCCESS),
                "PhysX producer stopped after failed Vulkan retirement");
    }
    ~Impl() {
        unload();
        drop(dispatcher);
        if(ticket)device.discard(ticket);
    }

    void transition(PhysicsBackend next) {
        // Each prepared world has its own context and handoff. Renderer
        // readers are retired by the host before this world changes owner.
        const bool reusable=next==PhysicsBackend::VulkanDirect && context && ready && gpu && gpu->reusable();
        require(retire()==VK_SUCCESS,"PhysX world cannot reset before Vulkan retirement");
        unload(reusable&&reuse.open(context));
    }

    void unload(bool keep=false) {
        if(!keep)reuse.close();
        ready=false;
        reports.reset();
        gpu.reset();
        dynamics.reset();
        drop(grip); drop(drive);
        objects.clear();
        drop(hand); drop(prop); drop(table); drop(floor);
        drop(material);
        drop(scene);
        if(!keep)drop(context);
    }

    void initRuntime(std::shared_ptr<PhysxContext::Runtime> shared) {
        require(bool(shared),"Missing PhysX SDK");
        runtime=std::move(shared);
        sdk=runtime->sdk;
        dispatcher=PxDefaultCpuDispatcherCreate(0); // avoid waking workers for two objects
        require(dispatcher!=nullptr,"PhysX dispatcher unavailable");
    }

    void setUpScene() {
        PxSceneDesc desc(sdk->getTolerancesScale());
        desc.cpuDispatcher=dispatcher;
        desc.gravity=PxVec3(0.f,-9.81f,0.f);
        desc.solverType=PxSolverType::ePGS;
        desc.flags|=PxSceneFlag::eENABLE_PCM;
        if (cfg.backend==PhysicsBackend::VulkanDirect) {
            PxVulkanExternalDeviceDesc d{};
            d.handles={device.instance,device.physicalDevice,device.device,device.family};
            d.queue=device.queue;
            d.owner=&owner;
            PxVulkanBufferAllocator buffers{};
            if(device.bind&&device.release)buffers={&device,
                [](void* token,VkBuffer buffer,const VkMemoryRequirements& needs,bool host,
                   void*& allocation,void*& mapping) noexcept {
                    auto& d=*static_cast<StudioSolverDevice*>(token);
                    return d.bind(d.token,buffer,&needs,host,&allocation,&mapping);
                },
                [](void* token,void* allocation) noexcept {
                    auto& d=*static_cast<StudioSolverDevice*>(token);
                    d.release(d.token,allocation);
                }};
            d.instanceApiVersion=device.apiVersion;
            if(device.timelineSemaphore)d.enabledFeatures|=PxVulkanDeviceFeature::eTIMELINE_SEMAPHORE;
            if(device.synchronization2)d.enabledFeatures|=PxVulkanDeviceFeature::eSYNCHRONIZATION_2;
            if(!context)context=PxCreateVulkanContextFromDeviceWithAllocator(*runtime->foundation,d,buffers);
            require(context!=nullptr,"Cannot initialize PhysX on the shared Vulkan device");
            const auto caps=PxGetVulkanDeviceCapabilities(*context);
            require(!(d.enabledFeatures&~caps.supportedFeatures)&&caps.enabledFeatures==d.enabledFeatures,
                    "PhysX Vulkan enabled feature declaration changed");
            if(device.traceSubmissions){
                const auto required=device.consumer&&device.consumer!=device.queue?
                    uint32_t(PxVulkanDeviceFeature::eTIMELINE_SEMAPHORE):0u;
                std::printf("capability_solver api=%u required=%u supported=%u declared=%u enabled=%u "
                            "timestamp_bits=%u timestamp_period_ns=%.9g\n",
                            caps.apiVersion,required,caps.supportedFeatures,d.enabledFeatures,
                            caps.enabledFeatures,caps.timestampValidBits,caps.timestampPeriod);
            }
#if defined(PX_VULKAN_SCENE_REUSE)
            if(reuse.active())PxResetVulkanComputeStatistics(*context);
#endif
            PxSetVulkanComputeStatisticsEnabled(*context,cfg.enableProfiling);
            desc.flags|=PxSceneFlag::eENABLE_GPU_DYNAMICS|PxSceneFlag::eENABLE_DIRECT_GPU_API|
                        PxSceneFlag::eDISABLE_SLEEPING;
            desc.broadPhaseType=PxBroadPhaseType::eGPU;
            desc.filterShader=cfg.enablePad ? Dynamics::padFilter : PxDefaultSimulationFilterShader;
            scene=PxCreateVulkanScene(*sdk,desc,*context);
            require(scene && PxGetVulkanSceneContext(*scene)==context,"Direct PhysX scene initialization failed");
        } else {
            desc.filterShader=cpuFilter;
            desc.simulationEventCallback=&cpuEvents;
            scene=sdk->createScene(desc);
            require(scene!=nullptr,"CPU PhysX scene initialization failed");
        }
    }

    void shape(PxRigidActor& body,const PxGeometry& geometry) {
        auto* part=PxRigidActorExt::createExclusiveShape(body,geometry,*material);
        require(part!=nullptr,"PhysX shape creation failed");
        part->setContactOffset(0.002f);
    }

    void sphere(PxRigidDynamic*& out,glm::vec3 start,float radius,float mass,bool tracked,bool enabled) {
        out=sdk->createRigidDynamic(PxTransform(px(start)));
        require(out!=nullptr,"Dynamic interaction body creation failed");
        if (!enabled) {
            // A shape-free kinematic retains the published ABI and cannot
            // collide with, drive or be grabbed by any authored actor.
            out->setRigidBodyFlag(PxRigidBodyFlag::eKINEMATIC,true);
            require(scene->addActor(*out),"Cannot insert inactive pose placeholder");
            return;
        }
        shape(*out,PxSphereGeometry(radius));
        require(PxRigidBodyExt::setMassAndUpdateInertia(*out,mass),"Physics mass properties invalid");
        out->setActorFlag(PxActorFlag::eDISABLE_GRAVITY,tracked);
        if (cfg.enablePad || cfg.enableFluid || !cfg.bodies.empty())
            out->setRigidBodyFlag(PxRigidBodyFlag::eENABLE_SPECULATIVE_CCD,true);
        out->setSleepThreshold(0.f);
        out->setLinearDamping(tracked ? 0.f : .18f);
        out->setAngularDamping(tracked ? .15f : .9f);
        out->setMaxLinearVelocity(tracked ? 3.f : 6.f);
        out->setMaxDepenetrationVelocity(1.5f);
        out->setSolverIterationCounts(8,2);
        require(scene->addActor(*out),"Dynamic interaction body insertion failed");
    }

    void rig() {
        material=sdk->createMaterial(.62f,.48f,.12f);
        require(material!=nullptr,"Cannot create physics material");
        constexpr float depth=tableHalfThickness;
        if (cfg.enableTable) {
            table=sdk->createRigidStatic(PxTransform(cfg.tableCenter.x,cfg.tableTop-depth,cfg.tableCenter.y));
            require(table!=nullptr,"Cannot create table");
            shape(*table,PxBoxGeometry(cfg.tableHalfExtent.x,depth,cfg.tableHalfExtent.y));
            require(scene->addActor(*table),"Cannot insert table");
        }
        floor=sdk->createRigidStatic(PxTransform(0.f,-.08f,0.f));
        require(floor!=nullptr,"Cannot create floor");
        shape(*floor,PxBoxGeometry(12.f,.08f,12.f));
        require(scene->addActor(*floor),"Cannot insert floor");
        sphere(hand,cfg.handStart,cfg.handRadius,.55f,true,cfg.enableHand);
        sphere(prop,cfg.propStart,cfg.propRadius,.18f,false,cfg.enableProp);
        objects.build(cfg,*sdk,*scene,*material);
        cpuEvents.hand=hand; cpuEvents.prop=prop; cpuEvents.table=table;
        if (!cfg.enableHand) return;
        drive=PxD6JointCreate(*sdk,nullptr,PxTransform(PxIdentity),hand,PxTransform(PxIdentity));
        require(drive!=nullptr,"Cannot attach hand drive");
        drive->setConstraintFlag(PxConstraintFlag::eDRIVE_LIMITS_ARE_FORCES,true);
        // The positional constraint is force limited so a blocked hand can
        // stay on the table while the tracking target continues downward.
        PxD6JointDrive spring(3200.f,84.f,55.f,false);
        if (cfg.enableJointReports) spring.flags|=PxD6JointDriveFlag::eOUTPUT_FORCE;
        for (unsigned i=0;i<3;i++) {
            drive->setMotion(PxD6Axis::Enum(i),PxD6Motion::eFREE);
            drive->setDrive(PxD6Drive::Enum(i),spring);
        }
        drive->setDrivePosition(PxTransform(px(cfg.handStart)),false);
    }

    PxVulkanComputeStatistics sdkBefore{};
    uint64_t callsBefore{};
    uint32_t publishedQueueCalls()const noexcept{
        return uint32_t(owner.submissions.load(std::memory_order_relaxed)-callsBefore);
    }
    void beginProfile(PhysicsPublishPath path,uint32_t slot) {
        auto& t=stats.publish;
        t={};
        t.path=path;
        t.slot=slot;
        t.sourceSlot=path==PhysicsPublishPath::Copy ? solvedSlot : slot;
        t.generation=generation;
        sdkBefore=PxGetVulkanComputeStatistics(*context);
        callsBefore=owner.submissions.load(std::memory_order_relaxed);
        owner.lockNs=owner.submitNs=0;
    }
    void recordQueue() {
        auto& t=stats.publish;
        t.queueSubmissions=publishedQueueCalls();
        t.publishSubmissions=t.queueSubmissions-t.solveSubmissions;
        t.queueLockMs=double(owner.lockNs.load())*1e-6;
        t.queueSubmitMs=double(owner.submitNs.load())*1e-6;
    }
    void endProfile() {
        auto& t=stats.publish;
        t.tick=sample.tick;
        recordQueue();
        const auto sdkAfter=PxGetVulkanComputeStatistics(*context);
        t.sdkWaits=uint32_t(sdkAfter.submissions-sdkBefore.submissions);
        t.sdkTimedSubmissions=uint32_t(sdkAfter.timedSubmissions-sdkBefore.timedSubmissions);
        t.sdkGpuMs=double(sdkAfter.gpuNanoseconds-sdkBefore.gpuNanoseconds)*1e-6;
        t.sdkWaitMs=double(sdkAfter.waitNanoseconds-sdkBefore.waitNanoseconds)*1e-6;
        if (t.path!=PhysicsPublishPath::Reuse)
            t.snapshotBytes=sample.dynamics.pad.range+sample.dynamics.fluid.range;
        if (t.path==PhysicsPublishPath::Copy) t.poseBytes=sample.gpu.bytes;
    }
    void simulate() {
        cpuEvents.report={};
        cpuEvents.report.strongestImpulse=-1.f;
        cpuEvents.report.generation=static_cast<uint32_t>(generation);
        const auto before=owner.profile ? Clock::now() : Clock::time_point{};
        require(scene->simulate(cfg.fixedDt),"PhysX simulation was not submitted");
        const auto submitted=owner.profile ? Clock::now() : Clock::time_point{};
        PxU32 status=0;
        require(scene->fetchResults(true,&status) && status==0,"PhysX simulation did not commit");
        const auto fetched=owner.profile ? Clock::now() : Clock::time_point{};
        if (dynamics) dynamics->finishSolve();
        if (owner.profile) {
            stats.publish.simulateMs=ms(submitted-before);
            stats.publish.fetchMs=ms(fetched-submitted);
            if (cfg.enableFluid) stats.publish.particleFetchMs=ms(Clock::now()-fetched);
            stats.publish.solveSubmissions=publishedQueueCalls();
        }
    }

    Readback gather(uint32_t slot,uint32_t maxPairs) {
        if (context) {
            const auto before=owner.profile ? Clock::now() : Clock::time_point{};
            gpu->acquireSlot(slot);
            auto copy=dynamics ? dynamics->prepareSnapshot(slot) : VK_NULL_HANDLE;
            if (owner.profile && dynamics) stats.publish.prepareMs=ms(Clock::now()-before);
            return gpu->read(*scene,slot,maxPairs,copy);
        }
        Readback result;
        PxRigidDynamic* bodies[]={hand,prop};
        for (uint32_t i=0;i<2;++i) {
            auto* b=bodies[i];
            result.poses.bodies[i]=b->getGlobalPose();
            result.poses.velocity[i]=b->getLinearVelocity();
            result.poses.angular[i]=b->getAngularVelocity();
        }
        result.contacts=cpuEvents.report;
        if (result.contacts.pairCount>maxPairs) {
            result.contacts.status=1;
            result.contacts.decoded=0;
        }
        if (gpu) result.gpu=gpu->uploadCpu(result.poses,slot,objects.cpuTransforms());
        return result;
    }

    void setBodies(const Readback& r) {
        sample.output=PhysicsOutput::Interactive;
        sample.hand=decode(r.poses,0);
        sample.prop=decode(r.poses,1);
        sample.gpu=r.gpu;
        solvedSlot=r.gpu.slot;
        sample.generation=generation;
        sample.dynamics=dynamics ? dynamics->state(r.gpu.slot) : DynamicsState{};
    }

    const PhysicsBuffers* direct() const {return context ? gpu.get() : nullptr;}

    std::optional<RigidState> bodyState(uint32_t id) const {
        if (id==propBody && !cfg.enableProp) return std::nullopt;
        if (id==propBody && sample.output==PhysicsOutput::Interactive) return sample.prop;
        const auto index=sample.output==PhysicsOutput::Interactive ? std::nullopt : objects.dynamicIndex(id);
        if(index)requireHealthy();
        const auto b=index ? std::optional{gpu->readBody(*scene,*index,generation,sample.tick)} : objects.state(id,direct(),solvedSlot);
        if (!b) return std::nullopt;
        const auto q=b->pose.q;
        return RigidState{vec3(b->pose.p),{q.x,q.y,q.z,q.w},vec3(b->linear),vec3(b->angular)};
    }

    void requestJoints(std::span<JointReaction> output,uint64_t tick,bool duringStep,bool merge) {
        const auto before=owner.profile ? Clock::now() : Clock::time_point{};
        if (!reports) reports=std::make_unique<JointReports>(objects.dynamicCount());
        const auto n=reports->request(output,tick,*scene,context ? gpu.get() : nullptr,objects,
                                      drive,grip,sample.grabbedId,merge);
        if (!owner.profile || !n) return;
        const auto bytes=sizeof(uint32_t)+2*n*sizeof(PxVec3);
        ++stats.jointBatches;
        stats.jointReports+=n;
        stats.jointBytes+=bytes;
        if (duringStep) {
            auto& t=stats.publish;
            t.jointReports=n;
            t.jointBytes=bytes;
            t.hostBytes+=bytes;
            t.jointRequestMs=ms(Clock::now()-before);
        }
    }

    bool readReactions(std::span<JointReaction> output,uint64_t epoch) {
        JointReports::clear(output);
        if (!cfg.enableJointReports || output.empty() || (epoch && epoch!=generation)) return false;
        requireHealthy();
        requestJoints(output,sample.tick,false,false);
        return reports->deliver(output,direct(),grip!=nullptr,generation);
    }

    void reportContacts(const ContactReport& r) {
        sample.contacts=latch.filter(r,static_cast<uint32_t>(generation));
        if (!sample.contacts.valid || !r.counterpart) return;
        sample.contacts.bodyId=r.counterpart==uint64_t(size_t(prop))
                            ? propBody : objects.contactId(r.counterpart);
    }

    // Handless scenes otherwise instantiate the three D6 solver pipelines
    // the first time a drive appears. Prime them before adding any authored
    // actor. Deleting a probe after inserting the real bodies would leave a
    // hole in the Direct node table, preventing the dense motion read path.
    struct StartupDrive {
        PxRigidDynamic* body{};
        PxD6Joint* joint{};
        void create(PxPhysics& physics,PxScene& world) {
            body=physics.createRigidDynamic(PxTransform(PxIdentity));
            require(body!=nullptr,"Cannot allocate isolated startup actor");
            body->setActorFlag(PxActorFlag::eDISABLE_GRAVITY,true);
            require(world.addActor(*body),"Cannot add isolated startup actor");
            attach(physics,*body);
        }
        void attach(PxPhysics& physics,PxRigidDynamic& target) {
            joint=PxD6JointCreate(physics,nullptr,PxTransform(PxIdentity),&target,PxTransform(PxIdentity));
            require(joint && joint->getConstraint()->getScene()==target.getScene(),"Cannot create isolated startup D6");
        }
        ~StartupDrive() {drop(joint);drop(body);}
    };

    // The SDK owns SceneWrite and SceneD6Read pipelines per scene. A warm
    // driver cache alone leaves their first pipeline and buffer construction
    // in the user's first interaction. Join startup requests to the existing
    // tick-zero publication. Never submit zero forces to a sleeping world.
    void warmScene(PxD6Joint* source) {
        const bool loads=cfg.warmLoads && (cfg.enableProp || objects.dynamicCount());
        const bool query=cfg.enableJointReports && source;
        if (!loads && !query) return;
        const auto start=Clock::now();
        if (loads) {
            // No authored input has been accepted yet. Only the already
            // zero external force/torque channels are written, never motion.
            std::vector<BodyLoad> zero;
            zero.reserve(objects.dynamicCount()+size_t(cfg.enableProp));
            if (cfg.enableProp) zero.push_back({propBody});
            for (const auto& b:cfg.bodies) if (b.mass>0) zero.push_back({b.id});
            require(objects.applyLoads(zero,cfg.enableProp ? prop : nullptr,*scene,gpu.get()),
                    "Cannot initialize external load storage");
            stats.prewarmLoads=uint32_t(zero.size());
        }
        if (query) {
            require(source->getGPUIndex()!=PX_MAX_U32,"Startup D6 has no device index");
            gpu->jointIndices()[0]=source->getGPUIndex();
            gpu->requestJoints(*scene,0,1,true);
            stats.prewarmReports=1;
            if (owner.profile) stats.publish.hostBytes+=sizeof(PxU32); // status only
        }
        stats.prewarmRequestMs=ms(Clock::now()-start);
    }

    // A short, disposable world triggers the lazy collision pipelines. It
    // owns no authored objects and is released before creating the real
    // scene, so warmup cannot alter world state, events, ticks or handles.
    void load(const PhysicsConfig& c) {
        requireHealthy();
        validateConfig(c,device);
        SceneReuse::Window window{reuse};
        uint32_t steps=0;
        bool primeDrive=false;
        double elapsed=0;
        if (c.prewarm && c.backend==PhysicsBackend::VulkanDirect) {
            bool box=false,canTarget=c.enableProp,grabbable=c.enableProp;
            for (const auto& b:c.bodies) if (b.mass>0) {
                box|=b.shape==BodyShape::Box;
                canTarget=true;
                grabbable|=b.grabbable;
            }
            const bool grasp=c.enableHand && grabbable;
            const bool driven=c.warmDrives && canTarget;
            primeDrive=driven && !c.enableHand;
            const uint32_t mask=1u|(c.enablePad ? 2u : 0u)|(c.enableFluid ? 4u : 0u)|
                                (box ? 8u : 0u)|(box && c.enablePad ? 16u : 0u)|
                                (c.enablePad && c.enableFluid ? 32u : 0u)|
                                (grasp ? 64u : 0u)|(driven ? 128u : 0u);
            if (mask&~warmed) {
                const auto begin=Clock::now();
                PhysicsConfig seed;
                seed.frameSlots=1;
                seed.enablePad=c.enablePad;
                seed.enableFluid=c.enableFluid;
                steps=2;
                auto target=seed.handStart;
                if (seed.enablePad) {
                    seed.handStart={seed.padCenter.x,seed.tableTop+.088f,seed.padCenter.y};
                    seed.propStart={seed.padCenter.x-.147f,seed.tableTop+.135f,seed.padCenter.y};
                    target={seed.padCenter.x,seed.tableTop+.022f,seed.padCenter.y};
                    steps=14;
                } else if (seed.enableFluid) {
                    seed.handStart={seed.fluidCenter.x,seed.tableTop+.138f,seed.fluidCenter.y};
                    target={seed.fluidCenter.x,seed.tableTop+.075f,seed.fluidCenter.y};
                    steps=8;
                }
                if (box) {
                    SceneBody block;
                    block.id=1; block.mass=.06f; block.halfExtents={.018f,.018f,.018f};
                    block.position=seed.enablePad ? glm::vec3(seed.padCenter.x+.067f,seed.tableTop+.071f,seed.padCenter.y)
                                                  : glm::vec3(.02f,seed.tableTop+.018f,.41f);
                    seed.bodies.push_back(block);
                }
                if (grasp) {
                    SceneBody handle;
                    handle.id=2; handle.shape=BodyShape::Sphere; handle.radius=.03f; handle.mass=.05f;
                    handle.position=seed.handStart+glm::vec3(0,.073f,0);
                    seed.bodies.push_back(handle);
                }
                seed.enableJointReports=c.enableJointReports;
                createScene(seed);
                BodyDrive probe{propBody,seed.propStart};
                probe.maxTorque=.01f;
                for (uint32_t i=0;i<steps;++i) {
                    PhysicsInput input{target,grasp && i==0,0};
                    if (driven && i==0) input.drives=std::span(&probe,1u);
                    const auto s=step(input);
                    if (grasp && i<2) require(i==0 ? s.justGrabbed : s.justReleased,
                                             "Isolated grasp startup failed");
                }
                transition(c.backend);
                warmed|=mask;
                elapsed=ms(Clock::now()-begin);
            }
        }
        ++generation;
        createScene(c,primeDrive);
        stats.prewarmSteps+=steps;
        stats.prewarmMs+=elapsed;
    }

    void createScene(const PhysicsConfig& c,bool primeDrive=false) {
        if(scene || !reuse.active())transition(c.backend);
        cfg=c;
        sample={}; stats={}; latch={}; topology=1;
        owner.profile=c.enableProfiling && c.backend==PhysicsBackend::VulkanDirect;
        setUpScene();
        const bool warm=context && cfg.prewarm && scene->getFlags().isSet(PxSceneFlag::eDISABLE_SLEEPING);
        if (warm && primeDrive) {
            const auto begin=Clock::now();
            {
                StartupDrive prepare;
                prepare.create(*sdk,*scene);
                simulate();
            }
            stats.prewarmSteps=1;
            stats.prewarmMs=ms(Clock::now()-begin);
        }
        rig();
        if (cfg.enablePad || cfg.enableFluid) {
            dynamics=std::make_unique<Dynamics>(*sdk,*scene,*context,reuse);
            dynamics->build(cfg,*material);
        }
        // A Direct scene requires one successful simulation before the first
        // device access. The settled startup sample belongs to tick zero.
        if (owner.profile) beginProfile(PhysicsPublishPath::Solve,0);
        simulate();
        if (device.device) {
            const auto hi=context ? hand->getGPUIndex() : 0;
            const auto pi=context ? prop->getGPUIndex() : 1;
            require(hi!=PX_MAX_U32 && pi!=PX_MAX_U32 && hi!=pi,"Dynamic GPU indices unavailable");
            gpu=std::make_unique<PhysicsBuffers>(device.device,reuse);
            gpu->init(device,cfg,context,
                      {uint64_t(size_t(hand)),uint64_t(size_t(prop)),uint64_t(size_t(table)),
                       0,static_cast<uint32_t>(generation)},hi,pi,objects.indices(context!=nullptr),&stats.publish);
        }
        slotTicks.assign(cfg.frameSlots,UINT64_MAX);
        StartupDrive probe;
        // A handless scene has no live D6 at tick zero. Temporarily
        // register a read source on the inactive shape-free placeholder.
        // Drop it after the fence. No solve or report cache sees it.
        if (warm && primeDrive && cfg.enableJointReports) probe.attach(*sdk,*hand);
        if (warm) warmScene(drive ? drive : probe.joint);
        auto r=gather(0,UINT32_MAX);
        slotTicks[0]=0;
        setBodies(r);
        reportContacts(r.contacts);
        if (owner.profile) endProfile();
        ready=true;
    }

    void updateGrip(bool down) {
        sample.justGrabbed=false;
        sample.justReleased=false;
        if (!down) {
            latch.rearm=false;
            if (grip) {drop(grip); sample.justReleased=true; sample.grabbedId=noBody;}
            return;
        }
        if (!cfg.enableHand || grip || latch.rearm || !sample.contacts.valid) return;
        const auto handPose=poseOf(sample.hand);
        const ReachScene world{handPose.p,cfg.handRadius,cfg.enableProp ? prop : nullptr,
            poseOf(sample.prop),cfg.propRadius,{table,floor,dynamics ? dynamics->support() : nullptr,
                                                dynamics ? dynamics->vessel() : nullptr}};
        const auto target=objects.nearest(world,direct(),solvedSlot);
        if (!target.body) return;
        // Anchor both local frames at the current centre of the prop. The
        // joint transfers reactions to the tracked hand without any pose write.
        // Direct GPU scenes accept D6 constraints. All six axes are locked by default.
        grip=PxD6JointCreate(*sdk,hand,handPose.transformInv(target.pose),target.body,PxTransform(PxIdentity));
        require(grip && grip->getConstraint()->getScene()==scene,"Unable to create grasp constraint");
        sample.justGrabbed=true;
        sample.grabbedId=target.id;
    }

    void publishDevice(uint32_t slot) {
        const auto before=owner.profile ? Clock::now() : Clock::time_point{};
        gpu->acquireSlot(slot);
        auto copy=dynamics ? dynamics->prepareSnapshot(slot) : VK_NULL_HANDLE;
        if (owner.profile) stats.publish.prepareMs=ms(Clock::now()-before);
        sample.gpu=gpu->publishDevice(*scene,slot,copy);
        sample.dynamics=dynamics ? dynamics->state(slot) : DynamicsState{};
        sample.output=PhysicsOutput::DeviceOnly;
        solvedSlot=slot;
        slotTicks[slot]=sample.tick;
    }

    PhysicsState publish(uint32_t slot) {
        requireHealthy();
        if (slot>=cfg.frameSlots) throw std::out_of_range("Physics frame slot");
        if (sample.output==PhysicsOutput::AdvanceOnly) {
            if (owner.profile) beginProfile(PhysicsPublishPath::DeviceOnly,slot);
            publishDevice(slot);
            if (owner.profile) endProfile();
            return sample;
        }
        const bool visual=sample.output==PhysicsOutput::DeviceOnly;
        const bool copySlot=gpu && slotTicks[slot]!=sample.tick;
        if (owner.profile) beginProfile(copySlot ? PhysicsPublishPath::Copy : PhysicsPublishPath::Reuse,slot);
        if (copySlot) {
            if (context) {
                const auto src=dynamics ? dynamics->state(solvedSlot) : DynamicsState{};
                const auto dst=dynamics ? dynamics->state(slot) : DynamicsState{};
                gpu->replicate(solvedSlot,slot,src,dst,visual);
            } else setBodies(gather(slot,UINT32_MAX));
            slotTicks[slot]=sample.tick;
        }
        if (gpu) {
            sample.gpu=visual ? gpu->deviceView(slot) : gpu->view(slot);
            sample.dynamics=dynamics ? dynamics->state(slot) : DynamicsState{};
        }
        if (owner.profile) endProfile();
        auto copy=sample;
        copy.justGrabbed=copy.justReleased=false;
        copy.contacts.entered=copy.contacts.exited=copy.contacts.cancelled=false;
        return copy;
    }

    bool submitLoads(std::span<const BodyLoad> loads) {
        const auto start=owner.profile ? Clock::now() : Clock::time_point{};
        const bool accepted=objects.applyLoads(loads,cfg.enableProp ? prop : nullptr,*scene,context ? gpu.get() : nullptr);
        if (owner.profile) stats.publish.loadRequestMs=ms(Clock::now()-start);
        return accepted;
    }

    PhysicsState step(const PhysicsInput& in) {
        requireHealthy();
        if (in.frameSlot>=cfg.frameSlots) throw std::out_of_range("Physics frame slot");
        const auto start=Clock::now();
        if (!in.reactions.empty()) JointReports::clear(in.reactions);
        // Keep hand IK and explicit capacity testing on the synchronous
        // contract. Scripts request Interactive whenever events are needed.
        const bool wantsVisual=in.output==PhysicsOutput::DeviceOnly || in.output==PhysicsOutput::AdvanceOnly;
        const bool visual=context && !cfg.enableHand && wantsVisual &&
            in.maxContactPairs==UINT32_MAX && (!cfg.enablePad || Dynamics::nativeContacts);
        const bool advance=visual && in.output==PhysicsOutput::AdvanceOnly;
        const bool named=in.posesOnly && context && in.output==PhysicsOutput::Interactive &&
            !cfg.enableHand && !cfg.enableProp && !dynamics && objects.dynamicCount()!=0 &&
            !in.grip && in.maxContactPairs==UINT32_MAX && in.loads.empty() && in.reactions.empty();
        if (owner.profile) beginProfile(named ? PhysicsPublishPath::BodyPoses : !visual ? PhysicsPublishPath::Solve :
            (advance ? PhysicsPublishPath::AdvanceOnly : PhysicsPublishPath::DeviceOnly),in.frameSlot);
        const auto target=px(in.target);
        if ((in.generation && in.generation!=generation) ||
            (in.effectiveTick && in.effectiveTick!=sample.tick+1) || !target.isFinite() ||
            (in.topology && in.topology!=topology) ||
            (!in.colliders.empty() && (topology==UINT64_MAX || !objects.prepareColliders(in.colliders))) ||
            target.magnitudeSquared()>10000.f ||
            (!in.drives.empty() && !objects.prepareDrives(in.drives,cfg.enableProp)) ||
            (!in.loads.empty() && !submitLoads(in.loads))) {
            ++stats.rejectedCommands;
            return publish(in.frameSlot);
        }
        if (!in.colliders.empty()){
            objects.applyColliders(in.colliders);
            ++topology;
        }
        if (!in.drives.empty() || objects.drivesActive()) objects.applyDrives(*sdk,prop,in.drives,cfg.enableJointReports);
        updateGrip(in.grip);
        if (!Dynamics::nativeContacts && cfg.enablePad) {
            // Only legacy SDKs require externally driven FEM shapes.
            const auto lead=cfg.fixedDt;
            dynamics->setDrivers(px(sample.hand.position+sample.hand.linearVelocity*lead),
                                 px(sample.prop.position+sample.prop.linearVelocity*lead));
            objects.syncPad(*dynamics,*gpu,solvedSlot,lead);
        }
        if (drive) drive->setDrivePosition(PxTransform(target),false);
        const bool visualLoad=visual && !in.loads.empty();
        if (visualLoad) gpu->queueLoadStatus();
        if(in.receipt){
            in.receipt->appliedTick=sample.tick+1;
            in.receipt->appliedNs=solverTimeNs();
        }
        simulate();
        if (visualLoad) gpu->finishLoadStatus();
        const auto solved=Clock::now();
        const bool query=cfg.enableJointReports && !in.reactions.empty();
        if (query) requestJoints(in.reactions,sample.tick+1,true,!visual);
        if (named) {
            const auto next=sample.tick+1;
            gpu->acquireSlot(in.frameSlot);
            const auto pose=gpu->readNamed(*scene,in.frameSlot);
            sample={};
            sample.contacts.sampled=false;
            sample.tick=next;
            sample.generation=generation;
            sample.gpu=pose;
            solvedSlot=in.frameSlot;
            slotTicks[solvedSlot]=next;
            stats.lastPublishSubmitMs=0;
            stats.lastPublishWaitMs=owner.profile ? stats.publish.waitMs : 0;
        } else if (visual) {
            const auto next=sample.tick+1;
            sample={};
            sample.tick=next;
            sample.generation=generation;
            sample.output=PhysicsOutput::AdvanceOnly;
            sample.contacts.sampled=false;
            sample.gpu.slot=in.frameSlot;
            if (!advance) publishDevice(in.frameSlot);
            stats.lastPublishSubmitMs=owner.profile ? stats.publish.poseMs+stats.publish.summarySubmitMs : 0;
            stats.lastPublishWaitMs=owner.profile ? stats.publish.waitMs : 0;
        } else {
            const auto r=gather(in.frameSlot,in.maxContactPairs);
            setBodies(r);
            reportContacts(r.contacts);
            if (!sample.contacts.valid) ++stats.invalidContacts;
            if (sample.contacts.cancelled) {
                drop(grip);
                sample.grabbedId=noBody;
                sample.justGrabbed=false;
            }
            sample.grabbed=grip!=nullptr;
            ++sample.tick;
            slotTicks[in.frameSlot]=sample.tick;
            stats.lastPublishSubmitMs=r.submitMs;
            stats.lastPublishWaitMs=r.waitMs;
        }
        sample.topology=topology;
        if (query) reports->deliver(in.reactions,direct(),grip!=nullptr,generation);
        ++stats.steps;
        if (owner.profile) endProfile();
        const auto end=Clock::now();
        stats.lastSolveMs=ms(solved-start);
        stats.lastReadMs=ms(end-solved);
        stats.lastStepMs=ms(end-start);
        return sample;
    }
};

PhysxSolver::World PhysxSolver::makeWorld(const StudioSolverDevice& device) {
    require(!device.status||device.status(device.token)==VK_SUCCESS,
            "PhysX device stopped after failed Vulkan retirement");
    return World(new Impl(device));
}

void PhysxSolver::Dispose::operator()(Impl* world) const noexcept {
    const auto& device=world->device;
    if(device.status&&device.status(device.token)!=VK_SUCCESS){
        // A failed frame may have kept the final PhysicsRead. If this is
        // its terminal callback, do not submit or wait on the device again.
        const auto terminal=device.retiring(device.token,device.device);
        if(terminal==VK_SUCCESS||terminal==VK_ERROR_DEVICE_LOST){
            Impl::releaseHeld(world,terminal);
            return;
        }
    }
    const auto status=world->retire();
    if(status==VK_SUCCESS){
        delete world;
        return;
    }
    // Keep *all* submission dependencies, including the SDK runtime, command
    // pools, context, owner callback, dynamics and scene. The reserved ticket
    // transfers without allocating even if the second failure was OOM.
    std::fprintf(stderr,"PhysX holding failed world for device retirement (%s, VkResult %d)\n",
                 status==VK_ERROR_DEVICE_LOST?"device lost":"completion unknown",int(status));
    const auto ticket=std::exchange(world->ticket,nullptr);
    if(!ticket||!device.retain(ticket,world,Impl::releaseHeld,status))std::terminate();
}

struct PhysxSolver::Loop {
    World ready;
    std::future<World> pending;
    void join(){
        if(pending.valid())ready=pending.get();
    }
};

PhysxSolver::PhysxSolver(const PhysxContext& sdk,const StudioSolverDevice& device,const PhysicsConfig& cfg)
    :impl_(makeWorld(device)) {
    validateConfig(cfg,impl_->device);
    impl_->initRuntime(sdk.runtime_);
    impl_->load(cfg);
}
PhysxSolver::~PhysxSolver()=default;
void PhysxSolver::reset(const PhysicsConfig& cfg) {
    finishLoop();
    impl_->load(cfg);
}
void PhysxSolver::prepareLoop() {
    impl_->requireHealthy();
    if(loop_)return;
    auto next=std::make_unique<Loop>();
    next->ready=makeWorld(impl_->device);
    auto& scene=*next->ready;
    scene.initRuntime(impl_->runtime);
    scene.warmed=impl_->warmed;
    scene.generation=impl_->generation;
    scene.load(impl_->cfg);
    loop_=std::move(next);
}
void PhysxSolver::rewindLoop(){
    impl_->requireHealthy();
    require(loop_!=nullptr,"No prepared physics loop");
    loop_->join();
    require(loop_->ready&&loop_->ready->generation==impl_->generation+1&&loop_->ready->sample.tick==0,
            "Unexpected prepared physics generation");
    std::swap(impl_,loop_->ready);
    // Only the retired world passes into this job. Every published frame
    // slot on it was drained by the player before rewindLoop(). No pointer
    // into the active scene, Session or the current controls is captured.
    auto retired=std::move(loop_->ready);
    const auto generation=impl_->generation;
    loop_->pending=std::async(std::launch::async,[world=std::move(retired),generation]() mutable {
        const auto config=world->cfg;
        world->generation=generation;
        world->load(config);
        return std::move(world);
    });
}
void PhysxSolver::finishLoop(){
    if(!loop_)return;
    auto final=std::move(loop_);
    final->join();
}
const PhysicsState& PhysxSolver::state() const {return impl_->sample;}
std::optional<RigidState> PhysxSolver::bodyState(uint32_t id) const {return impl_->bodyState(id);}
std::optional<uint32_t> PhysxSolver::packedIndex(uint32_t id) const {
    return impl_->objects.dynamicIndex(id);
}
gpu::TimelinePoint PhysxSolver::publicationReady() const noexcept {
    if(!impl_->context||impl_->sample.output==PhysicsOutput::AdvanceOnly)return {};
    return impl_->gpu->ready(impl_->sample.gpu.slot);
}
std::span<const std::byte> PhysxSolver::mappedTransforms() const {
    const auto& s=impl_->sample;
    if(s.output!=PhysicsOutput::Interactive || !s.gpu.buffer || !s.gpu.bodyCount)return {};
    return impl_->gpu->mappedTransforms(s.gpu.slot);
}
PhysicsState PhysxSolver::step(const PhysicsInput& input) {return impl_->step(input);}
PhysicsState PhysxSolver::publish(uint32_t slot) {return impl_->publish(slot);}
const PhysicsPublishMetrics& PhysxSolver::lastPublish() const noexcept {return impl_->stats.publish;}
bool PhysxSolver::lastComputeIntervals(std::span<PhysicsInterval> result) const noexcept {
    const auto& w=*impl_;
    if(!w.owner.profile||!w.context||result.size()!=lastPublish().sdkTimedSubmissions)return false;
    PxVulkanComputeInterval values[128];
    if(result.size()>std::size(values)||
       !PxCopyVulkanComputeIntervals(*w.context,w.sdkBefore.timedSubmissions,PxU32(result.size()),values))return false;
    for(size_t i=0;i<result.size();++i)result[i]={values[i].beginTicks,values[i].endTicks};
    return true;
}
bool PhysxSolver::readReactions(std::span<JointReaction> output,uint64_t generation) const {
    return impl_->readReactions(output,generation);
}
std::optional<PhysicsStorage> PhysxSolver::storage(bool standby) const {
    const Impl* world=standby ? (loop_ ? loop_->ready.get() : nullptr) : impl_.get();
    if(!world||!world->cfg.enableProfiling)return std::nullopt;
    PhysicsStorage result;
    if(world->context) {
        const auto sdk=PxGetVulkanComputeStatistics(*world->context);
        result.sdkDevice=sdk.deviceBytes;
        result.sdkMapped=sdk.mappedBytes;
    }
    if(world->dynamics)result.snapshotDevice=world->dynamics->localSize();
    if(world->gpu) {
        result.publishDevice=world->gpu->localSize();
        result.publishMapped=world->gpu->mappedSize();
    }
    return result;
}
uint64_t PhysxSolver::profiledQueueCalls()const noexcept{
    return impl_->owner.submissions.load(std::memory_order_relaxed);
}
PhysicsMetrics PhysxSolver::metrics() const {
    auto m=impl_->stats;
    m.errors=impl_->runtime->diagnostics.errors.load();
    m.warnings=impl_->runtime->diagnostics.warnings.load();
    if (impl_->context && impl_->cfg.enableProfiling) {
        const auto s=PxGetVulkanComputeStatistics(*impl_->context);
        if (impl_->gpu) m.bodyReadbacks=impl_->gpu->bodyReadbacks();
        m.sdkSubmissions=s.submissions;
        m.timedSdkSubmissions=s.timedSubmissions;
        m.sdkGpuNanoseconds=s.gpuNanoseconds;
        m.sdkWaitNanoseconds=s.waitNanoseconds;
        m.sdkPeakDeviceBytes=s.peakDeviceBytes;
    }
    return m;
}
} // namespace studio
