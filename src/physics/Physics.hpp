#pragma once
#include "gpu/Timeline.hpp"
#include "native/Solver.h"
#include "gpu/FailedSubmissions.hpp"
#include <vulkan/vulkan.h>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>
#include <cstddef>
#include <cmath>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <vector>
#include <utility>
#include <functional>
#include <stdexcept>
#include <filesystem>

namespace studio {
namespace simulation_detail { struct Store; }

// Physics borrows the application device. Share the same queue mutex with
// EVERY host-side submit/present. Do not call Physics while holding the mutex.
struct PhysicsDevice {
    VkInstance instance{};
    VkPhysicalDevice physicalDevice{};
    VkDevice device{};
    VkQueue queue{};
    uint32_t family{};
    uint32_t apiVersion = VK_API_VERSION_1_4;
    std::mutex* queueMutex{};
    // Enabled at logical-device creation. Physical support is insufficient.
    bool timelineSemaphore{},synchronization2{},calibratedTimestamps{};
    // Direct users must keep the device owner alive until all worlds and
    // readers have retired. Resolve failures before destroying the device.
    gpu::FailedSubmissions* failedSubmissions{};
    // Optional consumer on this device and in this queue family. Only a
    // distinct queue needs a release point for otherwise synchronous writes.
    VkQueue consumer{};
    // Optional host-side queue guard trace. Independent of GPU timestamp support.
    bool traceSubmissions{};
    // Optional device-owner storage. A successful bind returns disjoint
    // storage, the base of a coherent mapping for host buffers, and a token
    // released only after VkBuffer destruction. Both callbacks must outlive
    // every retained scene on the device (including failed submissions).
    struct Storage {
        void* user{};
        VkResult (*bind)(void*,VkBuffer,const VkMemoryRequirements&,bool,void*&,void*&) noexcept{};
        void (*release)(void*,void*) noexcept{};
    } storage;
};

enum class PhysicsBackend { VulkanDirect, Cpu };

enum class BodyShape { Box, Sphere };
inline constexpr float tableHalfThickness=.035f; // shared with the offline collision audit
inline constexpr uint32_t noBody = UINT32_MAX;
inline constexpr uint32_t propBody = 0; // built-in prop when enabled

struct SceneBody {
    uint32_t id{}; // unique and stable in [1,noBody)
    BodyShape shape = BodyShape::Box;
    glm::vec3 position{};
    glm::vec4 rotation{0,0,0,1}; // XYZW
    glm::vec3 halfExtents{.05f,.05f,.05f}; // metres, box
    float radius = .05f; // metres, sphere
    float mass = 0.f; // kg, zero makes a static obstacle
    bool grabbable = true; // dynamic bodies only
};

struct BodyLoad {
    uint32_t id{}; // propBody or dynamic scene body ID
    glm::vec3 force{}; // world newtons at the centre of mass, this step only
    glm::vec3 torque{}; // world newton metres, this step only
};

// World-space D6 target sampled at the end of this fixed interval.
// The solver limits each driven axis and incorporates contacts and loads.
struct BodyDrive {
    uint32_t id{};
    glm::vec3 position{};
    glm::vec4 rotation{0,0,0,1}; // XYZW
    glm::vec3 linearVelocity{}, angularVelocity{}; // m/s, rad/s
    float frequencyHz=6.f, dampingRatio=1.f;
    // Force per world axis in N and combined torque bound in N m.
    // Zero disables a channel. Omit the target to disable both.
    float maxForce=20.f, maxTorque=0.f;
};

struct PhysicsConfig {
    float tableTop = 0.99f;
    glm::vec2 tableCenter{0.0f, 0.47f};       // XZ, metres
    glm::vec2 tableHalfExtent{0.68f, 0.32f}; // XZ
    glm::vec3 propStart{-0.27f, 1.055f, 0.32f};
    float propRadius = 0.065f;
    glm::vec3 handStart{-0.40f, 1.18f, 0.23f};
    float handRadius = 0.040f;
    float fixedDt = 1.0f / 120.0f;
    PhysicsBackend backend = PhysicsBackend::VulkanDirect;
    uint32_t frameSlots = 3;
    bool enableProfiling = false;
    // Both options require VulkanDirect. CPU mode never silently degrades.
    bool enablePad = false;
    bool enableFluid = false;
    std::vector<SceneBody> bodies;
    bool enableTable = true;
    bool enableProp = true;
    bool enableHand = true;
    glm::vec2 padCenter{.210f,.360f}; // world XZ, support rests at tableTop
    glm::vec2 fluidCenter{.469f,.485f}; // world XZ, vessel rests at tableTop
    bool prewarm = false; // optional isolated device pipeline preparation at load
    bool enableJointReports = false; // export drive rows, no runtime read until requested
    // Startup hints for authored scenes. Both require prewarm + VulkanDirect.
    bool warmLoads = false; // allocate force and torque inputs for eligible actors
    bool warmDrives = false; // exercise authored positional and angular D6 drives
};

// Default Interactive returns contact events and CPU body state every tick.
// Without a hand or CPU consumer, request DeviceOnly on the display tick
// and AdvanceOnly on earlier fixed ticks. The actual mode is in PhysicsState.
enum class PhysicsOutput { Interactive, DeviceOnly, AdvanceOnly };

enum class JointSource { HandDrive, Grip, BodyDrive };

// Select a live D6 by role and logical ID. Grip accepts noBody as a
// wildcard. Output is always cleared when no report is available.
struct JointReaction {
    JointSource source=JointSource::HandDrive;
    uint32_t id=noBody; // requested body for Grip or BodyDrive
    bool observed{};
    // HandDrive and Grip act on the hand. BodyDrive acts on its target.
    // World force (N) and pure torque (N m) at the joint anchor.
    glm::vec3 force{},torque{};
    uint32_t bodyId=noBody; // resolved object for Grip or BodyDrive
    uint64_t generation{},tick{};
};

// Optional, caller-owned integration window. It never requests new data.
// The lever is anchor minus the chosen moment reference in world metres.
struct JointIntegral {
    glm::vec3 impulse{},angularImpulse{}; // N s and N m s
    uint64_t generation{},lastTick{},steps{};
    JointSource source=JointSource::HandDrive;
    uint32_t bodyId=noBody;
    double seconds{};
    bool add(const JointReaction&,float dt,glm::vec3 lever={}) noexcept;
    void reset() noexcept {*this={};}
};

// Resize an existing static primitive of the same type. Mass changes
// and dynamic inertia changes require a new scene generation.
struct ColliderSize {
    uint32_t id=noBody;
    BodyShape shape=BodyShape::Box;
    glm::vec3 halfExtents{};
    float radius{};
};
using PhysicsReceipt=StudioSolverReceipt;

struct PhysicsInput {
    glm::vec3 target{};   // centre of dynamic hand proxy, never teleported
    bool grip{};          // held, not an edge. A nearby prop can be picked up
    uint32_t frameSlot{}; // caller has retired the previous reader of this slot
    uint32_t maxContactPairs = UINT32_MAX; // test capacity rejection with zero
    uint64_t generation{}; // zero = current. Reject stale commands after reset
    std::span<const BodyLoad> loads{}; // consumed synchronously during step()
    PhysicsOutput output=PhysicsOutput::Interactive;
    // The complete active set for this step. Omission immediately releases
    // a target without resetting the body's velocity. Unique dynamic IDs.
    std::span<const BodyDrive> drives{};
    // Optional caller-owned values, filled synchronously for this tick.
    std::span<JointReaction> reactions{};
    // Interactive consumer of named-body state only. On eligible handless
    // Direct scenes skip the contact snapshot. Check contacts.sampled.
    bool posesOnly=false;
    uint64_t effectiveTick{}; // zero means the next step of the selected generation
    uint64_t topology{}; // zero selects the current collider revision
    std::span<const ColliderSize> colliders{};
    PhysicsReceipt* receipt{}; // optional, written synchronously before returning
};

struct RigidState {
    glm::vec3 position{};
    glm::vec4 rotation{0,0,0,1}; // XYZW
    glm::vec3 linearVelocity{};
    glm::vec3 angularVelocity{};
};

struct PhysicsContacts {
    bool valid{};
    bool handTable{}, propTable{}, handProp{};
    bool entered{}, exited{}; // hand vs table, valid samples only
    bool cancelled{}; // sustained missing data invalidated the latch
    uint32_t status{}, pairCount{}, requiredBytes{}, decodedPairs{};
    float handTableImpulse{}; // N s, zero for unavailable impulses
    float handPropImpulse{};
    glm::vec3 handImpulse{}; // combined normal impulse ON the hand, world N s
    uint32_t bodyId = noBody; // strongest hand contact among identifiable actors
    bool sampled=true; // false means deliberately unrequested, never an unknown event
};

// The allocator and every declared graph view must describe the same usage.
inline constexpr VkBufferUsageFlags poseBufferUsage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
    VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
inline constexpr VkBufferUsageFlags dynamicsBufferUsage=poseBufferUsage|VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;

struct PhysicsGpuPose {
    // Slang ByteAddressBuffer. Packed PxTransform hand at byte 0, prop at 28.
    // XYZW quaternion at +0 and XYZ position at +16. Require uint at 56 == 0.
    // Same-queue readers need a dependency before the first shader access.
    VkBuffer buffer{};
    VkDeviceSize bytes{};
    bool deviceSolved{};
    uint32_t slot{};
    // Dynamic SceneBody records start at byte 112, stride 28, in config
    // order after filtering mass > 0. Same quaternion/position convention.
    uint32_t bodyCount{};
};

struct DynamicsState {
    // Per-frame copies. Bind non-null ranges as StructuredBuffer<float4>.
    // xyz = solved world position, w = inverse mass. Row-major grid, x
    // increases with column, z with row. Null views describe disabled actors.
    VkDescriptorBufferInfo pad{}, fluid{};
    uint32_t padColumns{}, padRows{}, fluidCount{};
    float fluidRadius{};
};

struct PhysicsState {
    RigidState hand{}, prop{};
    PhysicsContacts contacts{};
    PhysicsGpuPose gpu{};
    bool grabbed{}, justGrabbed{}, justReleased{};
    uint64_t tick{}, generation{};
    DynamicsState dynamics{};
    uint32_t grabbedId = noBody; // propBody or dynamic scene body ID
    PhysicsOutput output=PhysicsOutput::Interactive; // hand/prop host values require Interactive
    uint64_t topology=1; // scene-local, independent of the sample sequence
};

enum class PhysicsPublishPath { None, Solve, Copy, Reuse, DeviceOnly, AdvanceOnly, BodyPoses };

struct PhysicsInterval {uint64_t beginTicks,endTicks;};

// Per-call telemetry on a profiled VulkanDirect scene. "Solve" includes
// device producer requests, summary, optional dynamics snapshot and the
// host consumption fence. "Copy" and "Reuse" never advance the world.
// "BodyPoses" is one blocking Direct request including submission. waitMs
// covers that entire call. poseBytes excludes the hidden hand and prop.
struct PhysicsPublishMetrics {
    PhysicsPublishPath path=PhysicsPublishPath::None;
    uint64_t generation{},tick{},readyTicks{},beginTicks{},summaryStartTicks{};
    uint32_t slot=UINT32_MAX,sourceSlot=UINT32_MAX;
    uint32_t timestampValidBits{},queueSubmissions{},solveSubmissions{},publishSubmissions{};
    uint32_t sdkWaits{},hostWaits{};
    float timestampPeriodNs{};
    bool readyValid{}; // complete GPU range for a blocking Solve or BodyPoses batch
    bool calibratedTimestamps{}; // KHR or EXT enabled on this device
    // One submission is sufficient for local durations. Comparing raw clocks
    // between submissions requires a shared device time domain, even on one queue.
    [[nodiscard]] double delayToMs(uint64_t stamp) const noexcept {
        if(!readyValid || !calibratedTimestamps || !timestampValidBits || timestampValidBits>64 ||
           !(timestampPeriodNs>0) || !std::isfinite(timestampPeriodNs))return -1;
        const uint64_t mask=UINT64_MAX>>(64-timestampValidBits);
        const uint64_t ticks=(stamp-readyTicks)&mask;
        if(ticks>mask/2)return -1;
        return double(ticks)*timestampPeriodNs*1.e-6;
    }
    // Bytes on the device, then bytes copied from mapped memory for the
    // fixed pose prefix, contact summary and optional load status.
    uint64_t poseBytes{},contactBytes{},snapshotBytes{},hostBytes{};
    double queueLockMs{},queueSubmitMs{}; // included in the call totals below
    double simulateMs{},fetchMs{},particleFetchMs{},prepareMs{};
    double poseMs{},contactMs{},summarySubmitMs{},waitMs{},consumeMs{};
    double summaryGpuMs{},snapshotGpuMs{};
    uint32_t jointReports{}; // distinct reports fetched on this step
    uint64_t jointBytes{};
    double jointRequestMs{};
    double loadRequestMs{}; // CPU validation and force/torque submission, before simulate
    // SDK GPU timestamps cover sdkTimedSubmissions of sdkWaits submissions.
    // SDK host fence waits can include earlier work on the shared queue.
    uint32_t sdkTimedSubmissions{};
    double sdkGpuMs{},sdkWaitMs{};
};

// VkMemoryRequirements of the active buffers. Mapped and device-local
// ranges can overlap. When the device owner suballocates SDK buffers, its
// VMA totals already include those ranges. Never add them a second time.
struct PhysicsStorage {
    uint64_t sdkDevice{},sdkMapped{},publishDevice{},publishMapped{},snapshotDevice{};
};

struct PhysicsMetrics {
    uint64_t steps{}, sdkSubmissions{}, timedSdkSubmissions{};
    uint64_t sdkGpuNanoseconds{}, sdkWaitNanoseconds{}, sdkPeakDeviceBytes{};
    uint64_t errors{}, warnings{}, rejectedCommands{}, invalidContacts{};
    double lastStepMs{}, lastSolveMs{}, lastReadMs{};
    uint32_t prewarmSteps{};
    double prewarmMs{};
    // Host wall time in the Direct publish path with enableProfiling.
    double lastPublishSubmitMs{}, lastPublishWaitMs{};
    PhysicsPublishMetrics publish{};
    uint64_t jointBatches{},jointReports{},jointBytes{}; // fresh, including diagnostics
    uint32_t prewarmLoads{},prewarmReports{}; // per-scene startup, excluded from jointBatches
    double prewarmRequestMs{}; // CPU preparation only, device work shares the tick-zero fence
    uint64_t bodyReadbacks{}; // profiled successful, blocking bodyState reads, excludes publication
    // ABI-side CPU row copies only. No device upload or publication is included.
    uint64_t inputBatches{},inputRows{},inputBytes{};
};

// One explicit process SDK can be shared by otherwise independent hosts,
// devices and scenes. It owns no queue or world. Readers keep it alive
// through their scene even after the initiating host releases its handle.
class PhysicsSdk final {
public:
    PhysicsSdk();
    // A trusted host can supply a resident provider instead of the configured
    // registration. The table and its code must outlive every acquired lease.
    // Optional host-side initializer for an instance's private context.
    // Runs once after successful open. It never crosses the C table.
    explicit PhysicsSdk(StudioSolverQuery,const std::function<void(void*)>& configure={});
private:
    friend class Physics;
    friend class PhysicsProvider;
    struct Runtime;
    explicit PhysicsSdk(const std::shared_ptr<Runtime>& pinned):runtime_(pinned){}
    std::shared_ptr<Runtime> runtime_;
};

// A supplied process SDK belongs to the embedding application. Otherwise
// remember the provider only while a scene, reader or device ticket holds it.
// A reactivation can share an old reader's foundation without keeping the
// provider resident after the last lease expires.
class PhysicsProvider final {
    std::optional<PhysicsSdk> supplied;
    std::weak_ptr<PhysicsSdk::Runtime> installed;
    std::function<std::filesystem::path()> module;
    bool enabled=true;
public:
    PhysicsProvider()=default;
    PhysicsProvider(PhysicsSdk sdk):supplied(std::move(sdk)){}
    // A trusted project host verifies its own file and digest again on every
    // cold registration. The resolver never runs on the simulation thread.
    explicit PhysicsProvider(std::function<std::filesystem::path()> resolve):module(std::move(resolve)){
        if(!module)throw std::invalid_argument("Empty solver resolver");
    }
    static PhysicsProvider disabled(){
        PhysicsProvider result;
        result.enabled=false;
        return result;
    }
    bool allowed()const noexcept{return enabled;}
    void check()const;
    PhysicsSdk acquire(const PhysicsDevice&);
};

class Physics final {
public:
    explicit Physics(const PhysicsDevice&, const PhysicsConfig& = {});
    Physics(const PhysicsSdk&,const PhysicsDevice&,const PhysicsConfig&);
    // Separate scene and dispatcher on the same borrowed device and process
    // SDK. The source must be quiescent while constructing the sibling.
    Physics(const Physics& domain,const PhysicsConfig&);
    ~Physics();
    Physics(const Physics&) = delete;
    Physics& operator=(const Physics&) = delete;
    PhysicsState step(const PhysicsInput&);
    // When display runs faster than simulation, refresh a retired slot WITHOUT
    // advancing time. Clearing one-shot events avoids double script playback.
    // A deferred AdvanceOnly tick becomes DeviceOnly on first publication.
    PhysicsState publish(uint32_t frameSlot);
    const PhysicsState& state() const;
    // After DeviceOnly or AdvanceOnly a dynamic query explicitly synchronizes
    // one actor on its first successful request per tick and generation.
    // Publication and event state are left untouched.
    std::optional<RigidState> bodyState(uint32_t id) const;
    // Low-frequency query. Reuses reports sampled by step() or another
    // query on this tick. Returns true if at least one source was observed.
    bool readReactions(std::span<JointReaction>,uint64_t generation=0) const;
    PhysicsMetrics metrics() const;
    // Profile-only cumulative queue callback count for the current world.
    // Safe during a step while reset, replacement and destruction are excluded.
    // It signals neither successful publication nor GPU completion.
    uint64_t profiledQueueCalls() const noexcept;
    // Profile-only snapshot. Never waits for or examines a pending worker.
    std::optional<PhysicsStorage> storage(bool standby=false) const;
    // Borrowed until the next step, publish or reset. No SDK query.
    const PhysicsPublishMetrics& lastPublish() const noexcept;
    // Producer only, immediately after a profiled step. Span length must
    // equal sdkTimedSubmissions. Failure never exposes a partial range.
    bool lastComputeIntervals(std::span<PhysicsInterval>) const noexcept;
    // Caller drains all in-flight reads before reset and destruction.
    void reset(const PhysicsConfig&);
    // Stage the next identical scene outside the frame loop. A rewind swaps
    // only after the caller drains every reference to the previous slots.
    void prepareLoop();
    void rewindLoop();
    void finishLoop();
private:
    friend struct simulation_detail::Store;
    // A publication slot is immutable until its readers complete. These
    // views may only be attached to a lease by the exclusive producer.
    std::span<const std::byte> mappedTransforms() const;
    gpu::TimelinePoint publicationReady() const noexcept;
    std::optional<uint32_t> packedIndex(uint32_t id) const;
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace studio
