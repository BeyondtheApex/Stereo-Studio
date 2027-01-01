// Small public-API regression for native, two-way Vulkan FEM/rigid contact.
// It deliberately creates no studio support plate or kinematic counterpart.
#include "../physics/Device.hpp"
#include <PxPhysicsAPI.h>
#include <PxVulkanDevice.h>
#include <PxVulkanDeformableSurface.h>
#include <PxVulkanDirectGPUAPI.h>
#include <extensions/PxDefaultCpuDispatcher.h>
#include <extensions/PxDefaultSimulationFilterShader.h>
#include <extensions/PxRigidActorExt.h>
#include <extensions/PxRigidBodyExt.h>

namespace {
using namespace physx;
using namespace studio_test;
using studio_test::vk;
constexpr PxU32 width=13,height=11,count=width*height;

template<class T> void drop(T*& p) {if (p) {p->release();p=nullptr;}}
struct QueueOwner final:PxVulkanDeviceOwner {
    std::mutex* mutex{};
    std::atomic<int> refs{1};
    void acquireReference() override {++refs;}
    void release() override {--refs;}
    void lockQueue() override {mutex->lock();}
    void unlockQueue() override {mutex->unlock();}
};
struct ErrorLog final:PxErrorCallback {
    std::atomic<PxU32> errors{};
    void reportError(PxErrorCode::Enum code,const char* text,const char* file,int line) override {
        if (code==PxErrorCode::eDEBUG_INFO) return;
        ++errors;
        std::fprintf(stderr,"%s at %s:%d\n",text,file,line);
    }
};
struct HostBuffer {
    VkDevice device{};
    VkBuffer handle{};
    VkDeviceMemory allocation{};
    void* host{};
    static constexpr VkDeviceSize bytes=64;
    void init(const PhysicsDevice& d) {
        device=d.device;
        VkBufferCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        ci.size=bytes;
        ci.usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        vk(vkCreateBuffer(device,&ci,nullptr,&handle),"buffer");
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(device,handle,&req);
        VkPhysicalDeviceMemoryProperties mem{};
        vkGetPhysicalDeviceMemoryProperties(d.physicalDevice,&mem);
        constexpr auto flags=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        uint32_t type=0;
        for (;type<mem.memoryTypeCount;type++)
            if ((req.memoryTypeBits&(1u<<type)) && (mem.memoryTypes[type].propertyFlags&flags)==flags) break;
        check(type<mem.memoryTypeCount,"host-visible memory");
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.memoryTypeIndex=type; ai.allocationSize=req.size;
        vk(vkAllocateMemory(device,&ai,nullptr,&allocation),"allocation");
        vk(vkBindBufferMemory(device,handle,allocation,0),"bind");
        vk(vkMapMemory(device,allocation,0,VK_WHOLE_SIZE,0,&host),"map");
    }
    ~HostBuffer() {
        if (host) vkUnmapMemory(device,allocation);
        if (handle) vkDestroyBuffer(device,handle,nullptr);
        if (allocation) vkFreeMemory(device,allocation,nullptr);
    }
};
struct Runtime {
    PxDefaultAllocator allocator;
    ErrorLog log;
    QueueOwner owner;
    HostBuffer index,data;
    PxFoundation* foundation{};
    PxPhysics* sdk{};
    PxVulkanContext* context{};
    PxDefaultCpuDispatcher* dispatcher{};
    void init(const PhysicsDevice& d) {
        owner.mutex=d.queueMutex;
        index.init(d); data.init(d);
        foundation=PxCreateFoundation(PX_PHYSICS_VERSION,allocator,log);
        check(foundation,"foundation");
        sdk=PxCreatePhysics(PX_PHYSICS_VERSION,*foundation,PxTolerancesScale());
        dispatcher=PxDefaultCpuDispatcherCreate(0);
        check(sdk && dispatcher,"runtime");
        PxVulkanExternalDeviceDesc desc{};
        desc.handles={d.instance,d.physicalDevice,d.device,d.family};
        desc.queue=d.queue;
        desc.owner=&owner;
        desc.instanceApiVersion=d.apiVersion;
        desc.enabledFeatures=PxVulkanDeviceFeature::eTIMELINE_SEMAPHORE;
        context=PxCreateVulkanContextFromDevice(*foundation,desc);
        check(context,"Vulkan physics context");
    }
    ~Runtime() {drop(context);drop(dispatcher);drop(sdk);drop(foundation);}
};

struct Report {PxTransform pose;PxVec3 velocity,angular;uint32_t status;};
static_assert(sizeof(Report)==56);
struct Fixture {
    Runtime& r;
    PxScene* scene{};
    PxDeformableSurface* cloth{};
    PxRigidDynamic* actor{};
    std::vector<PxVec4> position;
    bool direct{};
    explicit Fixture(Runtime& run):r(run) {}
    ~Fixture() {drop(cloth);drop(actor);drop(scene);}
    void create(bool api,bool tgs) {
        direct=api;
        PxSceneDesc desc(r.sdk->getTolerancesScale());
        desc.gravity=PxVec3(0);
        desc.solverType=tgs?PxSolverType::eTGS:PxSolverType::ePGS;
        desc.cpuDispatcher=r.dispatcher;
        desc.filterShader=PxDefaultSimulationFilterShader;
        desc.broadPhaseType=PxBroadPhaseType::eGPU;
        desc.flags|=PxSceneFlag::eENABLE_GPU_DYNAMICS|PxSceneFlag::eDISABLE_SLEEPING|PxSceneFlag::eENABLE_PCM;
        if (direct) desc.flags|=PxSceneFlag::eENABLE_DIRECT_GPU_API;
        scene=PxCreateVulkanScene(*r.sdk,desc,*r.context);
        check(scene,"scene");
    }
    void membrane() {
        std::vector<PxVec3> vertices;
        std::vector<PxU32> indices;
        std::vector<PxVec4> rest,vel(count,PxVec4(0.f));
        for (PxU32 row=0;row<height;row++) for (PxU32 col=0;col<width;col++) {
            const PxVec3 v((float(col)-6)*.02f,0,(float(row)-5)*.02f);
            const bool fixed=col==0||row==0||col==width-1||row==height-1;
            vertices.push_back(v);
            position.emplace_back(v,fixed ? 0.f : 1500.f);
            rest.emplace_back(v,0.f);
            if (row+1<height && col+1<width) {
                auto i=row*width+col;
                indices.insert(indices.end(),{i,i+width,i+1,i+1,i+width,i+width+1});
            }
        }
        PxTriangleMeshDesc meshDesc;
        meshDesc.points.data=vertices.data(); meshDesc.points.count=count; meshDesc.points.stride=sizeof(PxVec3);
        meshDesc.triangles.data=indices.data(); meshDesc.triangles.count=PxU32(indices.size()/3);
        meshDesc.triangles.stride=3*sizeof(PxU32);
        PxCookingParams params(r.sdk->getTolerancesScale());
        params.buildGPUData=true;
        params.meshPreprocessParams|=PxMeshPreprocessingFlag::eENABLE_VERT_MAPPING;
        auto* mesh=PxCreateTriangleMesh(params,meshDesc,r.sdk->getPhysicsInsertionCallback());
        auto* mat=r.sdk->createDeformableSurfaceMaterial(80000.f,.26f,.24f,.003f,.0001f,.06f,0.f);
        check(mesh && mat,"FEM assets");
        auto* shape=r.sdk->createShape(PxTriangleMeshGeometry(mesh),&mat,1,true,
                                    PxShapeFlag::eSIMULATION_SHAPE|PxShapeFlag::eSCENE_QUERY_SHAPE);
        drop(mesh);drop(mat);
        cloth=PxCreateVulkanDeformableSurface(*r.sdk,*r.context);
        check(shape && cloth && cloth->attachShape(*shape),"surface shape");
        drop(shape);
        check(scene->addActor(*cloth),"surface");
        cloth->getShape()->setContactOffset(.006f);
        cloth->getShape()->setRestOffset(.001f);
        cloth->setLinearDamping(4.f);
        cloth->setDeformableBodyFlag(PxDeformableBodyFlag::eDISABLE_SELF_COLLISION,true);
        cloth->setSolverIterationCounts(5,1);
        cloth->setNbCollisionSubsteps(1);
        cloth->setNbCollisionPairUpdatesPerTimestep(1);
        PxVulkanSurfaceHostData upload{position.data(),vel.data(),rest.data(),count};
        check(PxUploadVulkanSurfaceData(*cloth,upload,PxDeformableSurfaceDataFlag::eALL),"surface upload");
    }

    void rigid(unsigned kind,bool overlap,bool offset) {
        const auto q=PxQuat(.41f,PxVec3(0,1,0))*PxQuat(.3f,PxVec3(0,0,1));
        actor=r.sdk->createRigidDynamic(PxTransform(PxVec3(0,overlap?.024f:.104f,0),q));
        auto* mat=r.sdk->createMaterial(.36f,.25f,.1f);
        check(actor && mat,"rigid assets");
        auto* shape=kind==0 ? PxRigidActorExt::createExclusiveShape(*actor,PxSphereGeometry(.034f),*mat)
                  : kind==1 ? PxRigidActorExt::createExclusiveShape(*actor,PxCapsuleGeometry(.018f,.04f),*mat)
                  :           PxRigidActorExt::createExclusiveShape(*actor,PxBoxGeometry(.032f,.014f,.02f),*mat);
        drop(mat);
        check(shape,"rigid shape");
        shape->setContactOffset(.004f);
        if (offset) shape->setLocalPose(PxTransform(PxVec3(.016f,-.006f,.013f),PxQuat(-.32f,PxVec3(1,0,0))));
        check(PxRigidBodyExt::setMassAndUpdateInertia(*actor,.03f),"mass");
        if (offset) {
            actor->setCMassLocalPose(PxTransform(PxVec3(.003f,.006f,-.004f),PxQuat(.23f,PxVec3(0,1,0))));
            actor->setAngularVelocity(PxVec3(.38f,-2.56f,2.f));
        }
        actor->setLinearVelocity(PxVec3(0,overlap?0.f:-.55f,0));
        actor->setLinearDamping(0);
        actor->setAngularDamping(0);
        check(scene->addActor(*actor),"rigid actor");
    }
    Report step() {
        PxU32 status=0;
        scene->simulate(1.f/120);
        check(scene->fetchResults(true,&status) && !status,"simulate/fetch");
        Report out{};
        if (direct) {
            *static_cast<PxU32*>(r.index.host)=actor->getGPUIndex();
            PxVulkanRigidRead rr;
            rr.count=1;
            rr.indices=r.index.handle; rr.indexBytes=HostBuffer::bytes;
            rr.data=r.data.handle; rr.dataBytes=HostBuffer::bytes;
            rr.offsets[PxRigidDynamicGPUAPIReadType::eGLOBAL_POSE]=offsetof(Report,pose);
            rr.offsets[PxRigidDynamicGPUAPIReadType::eLINEAR_VELOCITY]=offsetof(Report,velocity);
            rr.offsets[PxRigidDynamicGPUAPIReadType::eANGULAR_VELOCITY]=offsetof(Report,angular);
            rr.statusOffset=offsetof(Report,status);
            check(PxGetVulkanRigidDynamicData(*scene,*r.context,rr),"Direct read");
            std::memcpy(&out,r.data.host,sizeof(Report));
            check(!out.status,"Direct status");
        } else {
            out.pose=actor->getGlobalPose();
            out.velocity=actor->getLinearVelocity();
            out.angular=actor->getAngularVelocity();
        }
        check(out.pose.isValid() && out.velocity.isFinite() && out.angular.isFinite(),"finite body");
        PxVulkanSurfaceHostData data{position.data(),nullptr,nullptr,count};
        check(PxDownloadVulkanSurfaceData(*cloth,data,PxDeformableSurfaceDataFlag::ePOSITION_INVMASS),"membrane download");
        return out;
    }
};

struct Measurement {
    float peak{},response{},low=.2f;
    unsigned onset=0;
    Report last;
};
constexpr const char* names[]={"sphere","capsule","box"};
Measurement run(Runtime& r,unsigned kind,bool overlap,bool offset,bool direct,bool tgs,bool trace) {
    Fixture f(r);
    f.create(direct,tgs); f.membrane(); f.rigid(kind,overlap,offset);
    Measurement m{};
    for (unsigned tick=1;tick<=36;tick++) {
        const auto a=f.step();
        m.last=a;
        m.response=std::max(m.response,a.velocity.y+(overlap?0.f:.55f));
        m.low=std::min(m.low,a.pose.p.y);
        float displacement=0;
        for (auto& v:f.position) {
            check(v.isFinite(),"finite membrane");
            displacement=std::max(displacement,-v.y);
        }
        m.peak=std::max(m.peak,displacement);
        if (!m.onset && displacement>.0001f) m.onset=tick;
        if (trace) std::printf("sample,%s,%s,%s,%u,%u,%u,%.8f,%.8f,%.8f,%.8f,%.8f,%.8f\n",
            tgs?"tgs":"pgs",direct?"direct":"regular",names[kind],unsigned(overlap),unsigned(offset),
            tick,a.pose.p.y,a.velocity.y,a.angular.x,a.angular.z,displacement,f.position[count/2].y);
    }
    std::printf("solver=%s api=%s body=%s overlap=%u offset=%u onset=%u peak_mm=%.4f low_y_mm=%.4f max_dvy=%.5f end_vy=%.5f\n",
         tgs?"tgs":"pgs",direct?"direct":"regular",names[kind],unsigned(overlap),unsigned(offset),
         m.onset,m.peak*1000,m.low*1000,m.response,m.last.velocity.y);
    return m;
}
}

int main(int argc,char** argv) try {
    setvbuf(stdout,nullptr,_IONBF,0);
    bool validation=false,trace=false;
    for (int i=1;i<argc;i++) {
        if (std::strcmp("--validation",argv[i])==0) validation=true;
        else if (std::strcmp("--trace",argv[i])==0) trace=true;
        else throw std::runtime_error("usage: studio_native_fem_check [--validation] [--trace]");
    }
    unsigned failed=0,cases=0;
    {
        studio_test::TestDevice device;
        device.init(validation);
        Runtime driver;
        driver.init(device.borrowed);
        for (bool tgs:{false,true}) for (unsigned j=0;j<7;j++) {
            const bool overlap=j==0,offset=j>=4;
            const unsigned kind=j ? (j-1)%3 : 0;
            Measurement regular{};
            for (bool direct:{false,true}) {
                auto m=run(driver,kind,overlap,offset,direct,tgs,trace);
                // A compliant membrane can dip below rest. A center below even its
                // lowest point, a missing deflection or an unchanged velocity are failures.
                bool ok=m.peak>=.001f && m.response>=.05f && m.low>=-m.peak && m.onset && m.onset<=24;
                if (!direct) regular=m;
                else {
                    // A bad center of mass or quaternion can still produce contact.
                    // Compare the physical outcome, without requiring matching float bits.
                    ok=ok && std::abs(int(m.onset)-int(regular.onset))<=1 &&
                       std::abs(m.peak-regular.peak)<.003f &&
                       (m.last.pose.p-regular.last.pose.p).magnitude()<.006f &&
                       (m.last.velocity-regular.last.velocity).magnitude()<.05f &&
                       (m.last.angular-regular.last.angular).magnitude()<.65f;
                }
                if (!ok) ++failed;
                ++cases;
            }
        }
        studio_test::check(driver.log.errors==0,"SDK diagnostics");
    }
    std::printf("native_FEM cases=%u failed=%u validation_errors=%u warnings=%u\n",cases,failed,
                studio_test::validationErrors.load(),studio_test::validationWarnings.load());
    studio_test::check(!studio_test::validationErrors && !studio_test::validationWarnings,"validation");
    studio_test::check(!failed,"missing or invalid two-way contact response");
    return 0;
} catch (std::exception const& e) {
    std::fprintf(stderr,"native_FEM FAIL %s\n",e.what());
    return 1;
}
