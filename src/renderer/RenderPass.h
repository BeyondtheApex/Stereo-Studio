// C ABI between an independent recording library and a Vulkan renderer.
// A library never owns a host object. All pointers describe read-only borrows
// valid for the duration of their callback. There is one recording owner.
// No exceptions, STL values or allocator ownership may cross this boundary.
#ifndef STUDIO_RENDER_PASS_H
#define STUDIO_RENDER_PASS_H
#include <stdint.h>
#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

#define STUDIO_RENDER_PASS_ABI 1u
#define STUDIO_PASS_INDEPENDENT 0u
#define STUDIO_PASS_SINGLE 1u
#define STUDIO_PASS_BATCH 2u
#define STUDIO_PASS_OK 0
#define STUDIO_PASS_INCOMPATIBLE 1
#define STUDIO_PASS_FAILED 2
#define STUDIO_PASS_DEVICE_LOST 3
#define STUDIO_PASS_READ 1u
#define STUDIO_PASS_WRITE 2u
#define STUDIO_PASS_UPDATE 3u
#define STUDIO_PASS_SAMPLE 4u
#define STUDIO_PASS_UNIFORM 5u

// Version one records compute commands outside dynamic rendering, on the
// host graphics/compute queue. Layout and queue family must be unchanged on
// return. The host owns all synchronization between graph steps. A plugin
// may use barriers inside its own work. Never begin, end, submit, reset or
// wait on a borrowed command buffer or queue.
typedef struct StudioRenderPort {
    uint32_t size, access;
    const char* name;
    VkBuffer buffer;                      // Exactly one of buffer and image.
    VkDeviceSize offset, bytes;           // Effective byte range.
    VkBufferUsageFlags bufferUsage;
    VkImage image;
    VkImageView view;
    VkImageViewType viewType;
    VkFormat format;
    VkImageUsageFlags imageUsage;
    VkSampleCountFlagBits samples;
    VkExtent3D extent;                    // Full size of the selected mip.
    VkImageSubresourceRange range;        // Absolute mip and layers.
    VkRect2D rect;                        // Valid region in that mip.
    VkImageLayout layout;
    VkPipelineStageFlags2 stages;
    VkAccessFlags2 accessMask;
    uint32_t queueFamily;
} StudioRenderPort;

typedef struct StudioRenderView {
    uint32_t size, reset;
    const char* id;                       // NULL for a view-independent call.
    uint64_t sample;                      // Committed producer ordinal, starts at 1.
    uint32_t portCount;
    const StudioRenderPort* ports;
} StudioRenderView;

typedef struct StudioRenderCreate {
    uint32_t size, abi;
    VkInstance instance;
    VkPhysicalDevice physicalDevice;
    VkDevice device;
    uint32_t queueFamily, slots;
    PFN_vkGetInstanceProcAddr getInstanceProcAddr;
    PFN_vkGetDeviceProcAddr getDeviceProcAddr;
    const char* node;
    const char* instanceId;
    const uint32_t* config;
    uint32_t configWords;
    // Metadata only. Resource handles are populated during record.
    const StudioRenderView* views;
    uint32_t viewCount;
} StudioRenderCreate;

// Optional module telemetry for each recording. The host zeroes this block
// and counts only submitted work. Layout conversion copies are never implicit.
typedef struct StudioRenderCommands {
    uint32_t dispatches, barriers;
    uint64_t copyBytes;
} StudioRenderCommands;

typedef struct StudioRenderRecord {
    uint32_t size, slot;
    VkCommandBuffer commands;
    uint64_t origin, epoch, sequence;      // Source identity, cut and sample.
    double seconds;
    int64_t predictedNs;
    const StudioRenderView* views;
    uint32_t viewCount;
    StudioRenderCommands* commandsRecorded;
} StudioRenderRecord;

// No allocation or fallible work after GPU submission. A cancelled record
// never publishes. A temporal instance must respect each view's reset bit.
// A completion semaphore is borrowed, never signalled or destroyed here.
typedef struct StudioRenderCommit {
    uint32_t size, slot, submitted;
    VkSemaphore completion;
    uint64_t value;
} StudioRenderCommit;

typedef struct StudioRenderPassApi {
    uint32_t size, abi;
    const char* name;
    uint32_t contract, configVersion;
    uint32_t mode, maxBatch, history, maxSlots;
    uint64_t persistentBytes, bytesPerSlot;
    int32_t (*create)(const StudioRenderCreate*, void** context);
    int32_t (*record)(void* context, const StudioRenderRecord*);
    void (*commit)(void* context, const StudioRenderCommit*);
    void (*destroy)(void* context);
    // Optional. Adopt a stable stream when regrouping views. The prior
    // instance remains live until its submissions retire. Share only the
    // per-view history, never its descriptor slots. Must leave prior intact
    // even if preparation of the candidate is subsequently cancelled.
    int32_t (*inherit)(void* context, uint32_t view, const void* prior, uint32_t priorView);
} StudioRenderPassApi;

// Manifest v1 exports studioRenderPass. Tables are immutable until unload.
// Return NULL for unsupported ABI versions.
typedef const StudioRenderPassApi* (*StudioRenderPassEntry)(uint32_t abi);
// Manifest v2 exports studioRenderPassByName for all host-recorded passes.
// The exact, case-sensitive name is borrowed during this query. Return NULL
// for unknown names. Each table and its callbacks must outlive every instance.
typedef const StudioRenderPassApi* (*StudioRenderPassByNameEntry)(uint32_t abi, const char* name);
#ifdef __cplusplus
}
#endif
#endif
