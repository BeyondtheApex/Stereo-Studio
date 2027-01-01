#pragma once
#include "core/Check.hpp"
#include "DrawFeatures.hpp"
#include "ArithmeticFeatures.hpp"
#include "ImageFeatures.hpp"
#include "ImageShape.hpp"
#include "MappedPool.hpp"
#include "CalibratedClock.hpp"
#include "DebugLabels.hpp"
#include "RaySupport.hpp"
#include "MeshSupport.hpp"
#include "Timeline.hpp"
#include "DeferredOwner.hpp"
#include <memory>
#include "Result.hpp"
#include <vma/vk_mem_alloc.h>
#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <span>
#include <source_location>
#include <stdexcept>
#include <string>
#include <vector>
namespace studio::gpu { struct Queue; class Graph; }
namespace studio {
constexpr uint32_t Frames = 3;
struct Buffer {
    VmaAllocator allocator{};
    VkBuffer handle{};
    VmaAllocation allocation{};
    VkDeviceSize bytes{};
    void* mapped{};
    VkBufferUsageFlags usage{};
    bool concurrent{}; // Created across both selected queue families.
    uint64_t identity{}; // Allocation lifetime, independent of driver handle reuse.
    static uint64_t freshIdentity()noexcept;
    Buffer()=default;
    Buffer(Buffer&& other) noexcept;
    Buffer& operator=(Buffer&& other) noexcept;
    Buffer(const Buffer&)=delete;
    Buffer& operator=(const Buffer&)=delete;
    ~Buffer();
    void write(const void*,size_t size,size_t offset=0);
    void invalidate(VkDeviceSize offset=0,VkDeviceSize size=VK_WHOLE_SIZE);
    void clear();
};
struct Image {
    VkDevice device{};
    VmaAllocator allocator{};
    VmaAllocation allocation{};
    VkImage handle{};
    VkImageView view{};
    VkFormat format{};
    VkExtent2D extent{};
    uint32_t layers{1},mips{1};
    gpu::ImageShape shape{};
    VkImageUsageFlags usage{};
    VkSampleCountFlagBits samples{VK_SAMPLE_COUNT_1_BIT};
    VkImageAspectFlags aspect{VK_IMAGE_ASPECT_COLOR_BIT};
    VkImageLayout layout{VK_IMAGE_LAYOUT_UNDEFINED};
    // Acquired projection arrays sometimes need independent layer attachments.
    // Build their 2D views once, before recording. They share the image owner.
    std::vector<VkImageView> slices;
    void prepareSlices();
    VkImageView slice(uint32_t layer)const;
    Image()=default;
    Image(Image&&) noexcept;
    Image& operator=(Image&&) noexcept;
    Image(const Image&)=delete;
    Image& operator=(const Image&)=delete;
    ~Image();
    void clear();
    void to(VkCommandBuffer,VkImageLayout);
};
void transition(VkCommandBuffer,VkImage,VkImageAspectFlags,VkImageLayout,VkImageLayout,
                uint32_t layers=1,uint32_t mips=1,uint32_t baseMip=0);
struct QueueBatch {
    const char* source; // static diagnostic label, never queued
    VkCommandBuffer command{};
    gpu::Graph* graph{};
    VkSemaphoreSubmitInfo wait{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    VkSemaphoreSubmitInfo signal{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    uint64_t recordStart{},version{};
    uint32_t slot{};
    // Borrowed only for submit(). Additional binary handles are distinct
    // from each other, wait/signal above, graph dependencies and returns.
    std::span<const VkSemaphoreSubmitInfo> binaryWaits{},binarySignals{};
    // A batch of independent foreign timeline handovers can share one
    // queue submission. Each entry must have a nonzero value and a
    // distinct semaphore (also distinct from WSI and graph leases).
    std::span<const VkSemaphoreSubmitInfo> timelineWaits{},timelineSignals{};
};
// Read by the owner after producers have stopped. A successful completion
// alone cannot authorize the retirement of an entry from another device.
struct DeviceTeardown {
    VkResult producer=VK_SUCCESS;
    VkResult firstWaitFailure=VK_SUCCESS;
    VkResult finalWait=VK_NOT_READY;
    VkResult result=VK_NOT_READY;
    uint32_t attempts{};
    bool released{};
};
// Consumed synchronously at device creation. Each destination is owned by
// the calling host and remains empty unless the entire creation succeeds.
struct DeviceBootstrap {
    enum class ComputeQueue { Disabled, SameFamily, Dedicated };
    struct Surface {
        VkSurfaceKHR* destination;
        std::function<VkSurfaceKHR(VkInstance)> create;
    };
    std::vector<const char*> instanceExtensions;
    std::vector<Surface> surfaces;
    std::function<void(VkInstanceCreateInfo&,VkInstance&)> createInstance;
    std::function<VkPhysicalDevice(VkInstance)> physicalDevice;
    // A custom creator (e.g. XR) owns vkCreateDevice, including its feature
    // declaration. Preserve the supplied required nodes and their selections.
    std::function<void(VkPhysicalDevice,VkDeviceCreateInfo&,VkDevice&)> createDevice;
    ComputeQueue computeQueue=ComputeQueue::Disabled;
    bool rayTracing{};
    gpu::MeshFeatures mesh{};
    // Request fixed-size sampled image tables with per-lane indices.
    // Runtime tables opt in to their additional flags via images.
    // Device::sampledImageIndexing reports the feature actually enabled.
    bool sampledImageIndexing{};
    gpu::ImageFeatures images{};
    gpu::ArithmeticFeatures arithmetic{};
};
enum class BufferSharing { Exclusive, GraphicsCompute };
struct Device {
    struct CoreFeatures {
        bool timelineSemaphore{},synchronization2{},multiview{},dynamicRendering{};
        constexpr bool complete()const noexcept{
            return timelineSemaphore&&synchronization2&&multiview&&dynamicRendering;
        }
    };
    // A supported feature can be absent from a logical device. Borrowers must
    // consume the declaration accepted at creation, never hardware support.
    CoreFeatures supportedCore{},enabledCore{};
    uint64_t generation{};
    VkInstance instance{};
    VkDebugUtilsMessengerEXT messenger{};
    gpu::DebugLabels debugLabels{};
    void debugName(const Buffer& b,const char* name)const noexcept{
        debugLabels.name(dev,VK_OBJECT_TYPE_BUFFER,b.handle,name);
    }
    void debugName(const Image& im,const char* name)const noexcept{
        debugLabels.name(dev,VK_OBJECT_TYPE_IMAGE,im.handle,name);
        debugLabels.name(dev,VK_OBJECT_TYPE_IMAGE_VIEW,im.view,name);
    }
    VkPhysicalDevice gpu{};
    VkPhysicalDeviceProperties props{};
    VkDevice dev{};
    VkQueue queue{};
    mutable std::mutex queueMutex;
    mutable gpu::FailedSubmissions failedSubmissions;
    uint32_t family{}, timestampBits{},api{VK_API_VERSION_1_4};
    uint32_t maxMultiviewViewCount{},maxMultiviewInstanceIndex{};
    gpu::DrawFeatures drawFeatures{};
    bool anisotropy{};
    bool shaderDrawParameters{};
    bool independentBlend{};
    bool sampledImageIndexing{};
    gpu::ImageFeatures images{};
    gpu::ArithmeticFeatures arithmetic{};
    VkPhysicalDeviceDescriptorIndexingProperties indexingLimits{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_PROPERTIES};
    std::atomic_uint64_t updateAfterBindDescriptors{};
    CalibratedClock calibratedClock{};
    bool presentationEnabled{};
    VmaAllocator allocator{};
    mutable gpu::MappedPool mappedPool;
    VkCommandPool temporary{};
    std::atomic_uint validationErrors{},validationWarnings{},loaderMessages{};
    VkDeviceSize maxMemoryAllocationSize{},maxBufferSize{};
    std::unique_ptr<gpu::RaySupport> raySupport;
    std::unique_ptr<gpu::MeshSupport> meshSupport;
    void init(const DeviceBootstrap&,bool validation,uint32_t deviceIndex,int version,
              bool requestRayQuery=false,bool requestProducerQueue=false);
    // A native producer borrows the selected queue and its matching external
    // synchronization object as a pair. Both fall back to the graphics pair.
    VkQueue producerQueue()const noexcept{return peer&&peer->family==family?peer->handle:queue;}
    std::mutex& producerMutex()const noexcept{return peer&&peer->family==family?peer->mutex:queueMutex;}
    gpu::Queue graphQueue()const noexcept;
    // Empty unless the requested route exists. An independent graph owner
    // needs its own command pool, resource pool and completion timeline.
    gpu::Queue computeQueue()const noexcept;
    bool owns(const gpu::Queue&)const noexcept;
    // One signal domain per queue owner. A diagnostic fence, when supplied,
    // remains the caller's responsibility and never owns a resource lease.
    VkResult submit(const QueueBatch&,gpu::TimelinePoint&,VkFence diagnostic={}) noexcept;
    bool issued(gpu::TimelinePoint point)const noexcept;
    uint64_t latest()const noexcept{return submittedValue.load(std::memory_order_acquire);}
    VkResult wait(gpu::TimelinePoint,uint64_t timeoutNs)const noexcept;
    // Destruction only. A lost device permits release, never consumption.
    VkResult finish(gpu::TimelinePoint)const noexcept;
    // A prefix of this owner's graphics queue. Later submissions cannot
    // delay retirement of an already released external image.
    gpu::TimelinePoint submittedPoint()const noexcept{return {completion,latest()};}
    bool tracingSubmissions()const noexcept{return traceSubmissions;}
    uint64_t recordStart()const noexcept;
    Calibration sampleClock()const;
    void traceTicks(gpu::TimelinePoint,uint64_t first,uint64_t last)const noexcept;
    // Includes Direct submissions from an asynchronous, retiring scene.
    VkResult drain(std::source_location=std::source_location::current()) const noexcept;
private:
    struct ProducerQueue {
        VkQueue handle{};
        std::mutex mutex;
        uint32_t family{},timestampBits{};
        VkSemaphore completion{};
        std::atomic_uint64_t submitted{},completed{};
    };
    std::unique_ptr<ProducerQueue> peer;
    VkResult close()noexcept;
    mutable std::atomic<VkResult> waitFailure{VK_SUCCESS};
    DeviceTeardown outcome{};
    Buffer allocateBuffer(VkDeviceSize,VkBufferUsageFlags,bool host,bool read,BufferSharing,
                          VmaAllocationCreateFlags);
    void rememberFailure(VkResult result)const noexcept;
    VkResult recordImmediate(const std::function<void(VkCommandBuffer)>&,uint64_t);
    VkSemaphore completion{};
    std::atomic_uint64_t submittedValue{};
    mutable std::atomic_uint64_t completedValue{};
    bool traceSubmissions{};
public:
    // Available after destroy(), including when it rejected the handoff.
    // Repeated destruction preserves the last real wait and its cause.
    DeviceTeardown teardown()const noexcept{return outcome;}
    void destroy();
    ~Device();
    Device()=default;
    Device(const Device&)=delete;
    Buffer buffer(VkDeviceSize,VkBufferUsageFlags,bool host=false,bool read=false,
                  BufferSharing sharing=BufferSharing::Exclusive);
    // One-shot host uploads. Retire the returned owner with the transfer.
    Buffer staging(VkDeviceSize);
    Image image(VkExtent2D,VkFormat,VkImageUsageFlags,uint32_t layers=1,uint32_t mips=1,
                VkSampleCountFlagBits samples=VK_SAMPLE_COUNT_1_BIT);
    // Texture2DArray remains an array when a batch contains a single view.
    Image arrayImage(VkExtent2D,VkFormat,VkImageUsageFlags,uint32_t layers,uint32_t mips=1,
                     VkSampleCountFlagBits samples=VK_SAMPLE_COUNT_1_BIT);
    Image external(VkImage,VkExtent2D,VkFormat,uint32_t layers=1,
                   VkImageUsageFlags usage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
    // Pass all temporary owners used by this submission. Borrowed objects
    // must remain owned by an enclosing device child until queue retirement.
    template<class... T>
    void immediate(const std::function<void(VkCommandBuffer)>& record,T&... resources){
        immediateFor(UINT64_MAX,record,resources...);
    }
    template<class... T>
    void immediateFor(uint64_t timeout,const std::function<void(VkCommandBuffer)>& record,T&... resources){
        auto owner=std::make_unique<gpu::Backup<T...>>(dev);
        auto result=recordImmediate(record,timeout);
        if(!gpu::terminal(result)){
            owner->take(resources...);
            gpu::retain(failedSubmissions,owner,result);
        }
        checkResult(result,"GPU immediate transfer");
    }
};
} // namespace studio
