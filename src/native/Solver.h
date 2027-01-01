#pragma once
// Optional solver service. The ABI is independent of studio_module_v2.
// All input arrays are borrowed through one call. Output spans are owned by
// the caller, except for immutable publication memory held by a read lease.
// Registration, scene changes and ticket reservation are cold operations.
#include <stdint.h>
#include <vulkan/vulkan_core.h>
#if defined(__cplusplus)
extern "C" {
#endif
#pragma pack(push,8)

#define STUDIO_SOLVER_ABI 1u
#define STUDIO_SOLVER_LAYOUT 0x53564C32u
#define STUDIO_SOLVER_DIRECT 0u
#define STUDIO_SOLVER_CPU 1u
#define STUDIO_SOLVER_BOX 0u
#define STUDIO_SOLVER_SPHERE 1u
#define STUDIO_SOLVER_HAND_DRIVE 0u
#define STUDIO_SOLVER_GRIP 1u
#define STUDIO_SOLVER_BODY_DRIVE 2u
#define STUDIO_SOLVER_NO_BODY UINT32_MAX
#define STUDIO_SOLVER_INTERACTIVE 0u
#define STUDIO_SOLVER_DEVICE_ONLY 1u
#define STUDIO_SOLVER_ADVANCE_ONLY 2u
#define STUDIO_SOLVER_PREPARE 1u
#define STUDIO_SOLVER_REWIND 2u
#define STUDIO_SOLVER_FINISH 3u
#define STUDIO_SOLVER_ERROR 1u
#define STUDIO_SOLVER_ARGUMENT 2u
#define STUDIO_SOLVER_RANGE 3u
#define STUDIO_SOLVER_LOGIC 4u
#define STUDIO_SOLVER_MEMORY 5u

typedef struct StudioSolverFailure {
    uint32_t code;
    char text[508];
} StudioSolverFailure;

typedef void (*StudioSolverRelease)(void* world,VkResult completion);
// The provider receives an opaque host token and callbacks. It cannot
// dereference host queues' mutexes, allocators, or retirement registries.
typedef struct StudioSolverDevice {
    VkInstance instance;
    VkPhysicalDevice physicalDevice;
    VkDevice device;
    VkQueue queue,consumer;
    uint32_t family,apiVersion;
    uint32_t timelineSemaphore,synchronization2,calibratedTimestamps,traceSubmissions;
    void* token;
    void (*lock)(void*);
    void (*unlock)(void*);
    VkResult (*bind)(void*,VkBuffer,const VkMemoryRequirements*,uint32_t,void**,void**);
    void (*release)(void*,void*);
    VkResult (*status)(void*);
    VkResult (*retiring)(void*,VkDevice);
    // Preallocate one retention ticket per world. A failed transfer never
    // allocates and pins the provider binary through the release callback.
    void* (*reserve)(void*);
    void (*discard)(void*);
    uint32_t (*retain)(void*,void*,StudioSolverRelease,VkResult);
} StudioSolverDevice;

// Packed record definitions for the byte spans below. All positions are
// world metres, rotations XYZW and fixed steps in seconds. Body IDs are
// local to the scene generation. The optional built-in prop has ID zero.
typedef struct StudioSolverBody {
    uint32_t id,shape;
    float position[3],rotation[4],halfExtents[3],radius,mass;
    uint8_t grabbable;
} StudioSolverBody;
typedef struct StudioSolverLoad {
    uint32_t id;
    float force[3],torque[3];
} StudioSolverLoad;
typedef struct StudioSolverDrive {
    uint32_t id;
    float position[3],rotation[4],linearVelocity[3],angularVelocity[3];
    float frequencyHz,dampingRatio,maxForce,maxTorque;
} StudioSolverDrive;
// Batch resizing of existing static primitive colliders. Dimensions are metres, shape
// and body ID must match the supplied topology. One revision per batch.
typedef struct StudioSolverCollider {
    uint32_t id,shape;
    float halfExtents[3],radius;
} StudioSolverCollider;
// Optional observation in the provider's monotonic clock domain. A rejected
// command has no applied time or applied tick. Times are nanoseconds.
typedef struct StudioSolverReceipt {
    uint64_t generation,requestedTick,appliedTick,feedbackTick,topology;
    uint64_t receivedNs,appliedNs,feedbackNs;
} StudioSolverReceipt;
typedef struct StudioSolverReaction {
    uint32_t source,id;
    uint8_t observed;
    float force[3],torque[3];
    uint32_t bodyId;
    uint64_t generation,tick;
} StudioSolverReaction;

typedef struct StudioSolverConfig {
    float tableTop,tableCenter[2],tableHalfExtent[2];
    float propStart[3],propRadius,handStart[3],handRadius,fixedDt;
    uint32_t backend,frameSlots,enableProfiling,enablePad,enableFluid;
    const void* bodies;
    uint32_t bodyCount,bodyStride;
    uint32_t enableTable,enableProp,enableHand;
    float padCenter[2],fluidCenter[2];
    uint32_t prewarm,enableJointReports,warmLoads,warmDrives;
} StudioSolverConfig;

typedef struct StudioSolverInput {
    uint64_t generation,effectiveTick;
    float target[3];
    uint32_t grip,slot,maxContactPairs,output,posesOnly;
    const void* loads;
    const void* drives;
    void* reactions;
    uint32_t loadCount,loadStride,driveCount,driveStride,reactionCount,reactionStride;
    uint64_t topology;
    const void* colliders;
    uint32_t colliderCount,colliderStride;
    StudioSolverReceipt* receipt;
} StudioSolverInput;

typedef struct StudioSolverRigid {
    float position[3],rotation[4],linearVelocity[3],angularVelocity[3];
} StudioSolverRigid;
typedef struct StudioSolverContacts {
    uint8_t valid,handTable,propTable,handProp,entered,exited,cancelled;
    uint32_t status,pairCount,requiredBytes,decodedPairs;
    float handTableImpulse,handPropImpulse,handImpulse[3];
    uint32_t bodyId;
    uint8_t sampled;
} StudioSolverContacts;
typedef struct StudioSolverPose {
    VkBuffer buffer;
    VkDeviceSize bytes;
    uint8_t deviceSolved;
    uint32_t slot,bodyCount;
} StudioSolverPose;
typedef struct StudioSolverDynamics {
    VkDescriptorBufferInfo pad,fluid;
    uint32_t padColumns,padRows,fluidCount;
    float fluidRadius;
} StudioSolverDynamics;
typedef struct StudioSolverState {
    StudioSolverRigid hand,prop;
    StudioSolverContacts contacts;
    StudioSolverPose gpu;
    uint8_t grabbed,justGrabbed,justReleased;
    uint64_t tick,generation;
    StudioSolverDynamics dynamics;
    uint32_t grabbedId,output;
    uint64_t topology;
} StudioSolverState;
typedef struct StudioSolverView {
    VkSemaphore timeline;
    uint64_t value;
    const void* mapped;
    uint64_t mappedBytes;
} StudioSolverView;
typedef struct StudioSolverInterval {uint64_t beginTicks,endTicks;} StudioSolverInterval;
typedef struct StudioSolverStorage {
    uint64_t sdkDevice,sdkMapped,publishDevice,publishMapped,snapshotDevice;
} StudioSolverStorage;
typedef struct StudioSolverProfile {
    uint32_t path;
    uint64_t generation,tick,readyTicks,beginTicks,summaryStartTicks;
    uint32_t slot,sourceSlot,timestampValidBits,queueSubmissions,solveSubmissions,publishSubmissions;
    uint32_t sdkWaits,hostWaits;
    float timestampPeriodNs;
    uint8_t readyValid,calibratedTimestamps;
    uint64_t poseBytes,contactBytes,snapshotBytes,hostBytes;
    double queueLockMs,queueSubmitMs,simulateMs,fetchMs,particleFetchMs,prepareMs;
    double poseMs,contactMs,summarySubmitMs,waitMs,consumeMs,summaryGpuMs,snapshotGpuMs;
    uint32_t jointReports;
    uint64_t jointBytes;
    double jointRequestMs,loadRequestMs;
    uint32_t sdkTimedSubmissions;
    double sdkGpuMs,sdkWaitMs;
} StudioSolverProfile;
typedef struct StudioSolverMetrics {
    uint64_t steps,sdkSubmissions,timedSdkSubmissions,sdkGpuNanoseconds,sdkWaitNanoseconds,sdkPeakDeviceBytes;
    uint64_t errors,warnings,rejectedCommands,invalidContacts;
    double lastStepMs,lastSolveMs,lastReadMs;
    uint32_t prewarmSteps;
    double prewarmMs,lastPublishSubmitMs,lastPublishWaitMs;
    StudioSolverProfile publish;
    uint64_t jointBatches,jointReports,jointBytes;
    uint32_t prewarmLoads,prewarmReports;
    double prewarmRequestMs;
    uint64_t bodyReadbacks;
    uint64_t inputBatches,inputRows,inputBytes;
} StudioSolverMetrics;

// Opaque context and scene handles are owned and destroyed by the provider.
// Only queueCalls may be read concurrently with a solver step. Every other
// entry is serialized by the single simulation writer. Queries never advance.
typedef struct StudioSolver {
    uint32_t abi,size,layout,deviceSize,configSize,inputSize,stateSize,metricsSize;
    void* (*open)(StudioSolverFailure*);
    void (*close)(void*);
    void* (*create)(void*,const StudioSolverDevice*,const StudioSolverConfig*,StudioSolverFailure*);
    void (*destroy)(void*);
    uint32_t (*reset)(void*,const StudioSolverConfig*,StudioSolverFailure*);
    uint32_t (*loop)(void*,uint32_t,StudioSolverFailure*);
    uint32_t (*step)(void*,const StudioSolverInput*,StudioSolverState*,StudioSolverFailure*);
    uint32_t (*publish)(void*,uint32_t,StudioSolverState*,StudioSolverFailure*);
    void (*state)(void*,StudioSolverState*);
    uint32_t (*body)(void*,uint32_t,StudioSolverRigid*,StudioSolverFailure*);
    uint32_t (*reactions)(void*,void*,uint32_t,uint32_t,uint64_t,StudioSolverFailure*);
    uint32_t (*lane)(void*,uint32_t,uint32_t*);
    void (*view)(void*,StudioSolverView*);
    void (*metrics)(void*,StudioSolverMetrics*);
    uint64_t (*queueCalls)(void*);
    uint32_t (*storage)(void*,uint32_t,StudioSolverStorage*);
    void (*profile)(void*,StudioSolverProfile*);
    uint32_t (*intervals)(void*,StudioSolverInterval*,uint32_t);
    // Optional basenames of application-local libraries whose code must
    // stay mapped after first use. Does not pin contexts or solver objects.
    const char* const* processLibraries;
    uint32_t processLibraryCount;
} StudioSolver;
typedef const StudioSolver* (*StudioSolverQuery)(uint32_t abi,uint32_t layout);

#pragma pack(pop)
#if defined(__cplusplus)
}
#endif
