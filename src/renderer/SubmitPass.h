// Optional independent queue service. No native handles appear in the authoring IR.
#ifndef STUDIO_SUBMIT_PASS_H
#define STUDIO_SUBMIT_PASS_H
#include "RenderPass.h"

#ifdef __cplusplus
extern "C" {
#endif

#define STUDIO_SUBMIT_PASS_ABI 1u
#define STUDIO_SUBMIT_D3D12_RESOURCE 1u
#define STUDIO_SUBMIT_D3D12_FENCE 1u
#define STUDIO_SUBMIT_OPAQUE_WIN32_MEMORY 2u
#define STUDIO_SUBMIT_OPAQUE_WIN32_TIMELINE 2u
#define STUDIO_SUBMIT_MAX_RESOURCES 64u
#define STUDIO_NOT_QUEUED 0u
#define STUDIO_QUEUED 1u
#define STUDIO_QUEUE_UNKNOWN 2u

// One physical allocation for each distinct logical resource in each
// frame slot. Ports may select distinct layers of one array allocation.
// Buffers have format VK_FORMAT_UNDEFINED, bytes > 0 and no image usage.
typedef struct StudioSubmitResource {
    uint32_t size, index;
    VkFormat format;
    uint32_t width, height, layers;
    VkImageUsageFlags imageUsage;
    VkBufferUsageFlags bufferUsage;
    uint64_t bytes;
} StudioSubmitResource;

typedef struct StudioSubmitCreate {
    uint32_t size, abi, slots, nodeMask;
    uint8_t luid[8];
    uint64_t deviceId, generation;
    const char* node;
    const char* instanceId;
    const uint32_t* config;
    uint32_t configWords;
    const StudioSubmitResource* resources;
    uint32_t resourceCount;
    const StudioRenderView* views; // Metadata only, in TS order.
    uint32_t viewCount;
    // View-major, followed by port order. Maps to resources[].
    const uint32_t* portResources;
    uint32_t portCount; // Total over all views, each view has its own portCount.
} StudioSubmitCreate;

// The adapter creates committed resources and two separate fences with
// initial value zero. The host imports each NT handle once. releaseHandles
// closes the adapter's handles after import or on failure, never the objects.
typedef struct StudioSubmitImports {
    uint32_t size, nodeMask;
    uint8_t luid[8];
    uint64_t deviceId, generation;
    void** resources;              // Host storage [slot * resourceCount + index].
    uint32_t count;                // Capacity supplied by host.
    void* ready;                   // Single writer is the Vulkan host.
    void* returned;                // Single writer is the external queue.
    uint64_t sharedBytes, privateBytes;
} StudioSubmitImports;

// Opaque Win32 handles carry no queryable memory type. Only this
// transport receives the extended block (base.size covers the entire
// block). The exporter fills host-owned arrays matching base.resources,
// using identical dedicated allocations on the same device and driver.
typedef struct StudioSubmitOpaqueImports {
    StudioSubmitImports base;
    uint8_t deviceUUID[VK_UUID_SIZE], driverUUID[VK_UUID_SIZE];
    uint32_t* memoryTypes;
    uint64_t* allocationBytes;
} StudioSubmitOpaqueImports;

// One authorization covers all views in the node. Use the stable mappings
// from create. No command buffer or host queue is available to this service.
typedef struct StudioSubmitRequest {
    uint32_t size, slot;
    uint64_t deviceId, generation, readyValue, returnValue, coverage;
    uint64_t origin, epoch, sequence;
    double seconds;
    int64_t predictedNs;
    const StudioRenderView* views; // reset and sample are per logical view.
    uint32_t viewCount;
} StudioSubmitRequest;

// Fill state even on failure. NOT_QUEUED guarantees no work or queue wait
// was enqueued. QUEUED promises that the agreed return fence signal was
// enqueued after the final access (including read-only inputs). Any other
// outcome quarantines the whole generation. Coverage is a bit per resource.
typedef struct StudioSubmitReceipt {
    uint32_t size, state, slot;
    uint64_t deviceId, generation, value, coverage;
    StudioRenderCommands commands;
} StudioSubmitReceipt;

typedef struct StudioSubmitCommit {
    uint32_t size, slot, published;
    uint64_t deviceId, generation, value;
} StudioSubmitCommit;

typedef struct StudioSubmitPassApi {
    uint32_t size, abi;
    const char* name;
    uint32_t contract, configVersion, mode, maxBatch, history, maxSlots;
    uint32_t memoryType, semaphoreType;
    int32_t (*create)(const StudioSubmitCreate*, StudioSubmitImports*, void** context);
    void (*releaseHandles)(void* context);
    int32_t (*submit)(void* context, const StudioSubmitRequest*, StudioSubmitReceipt*);
    // Exactly once after every submit attempt, including failed/unknown.
    // Notification only. No enqueue, allocation or fallible operation.
    void (*commit)(void* context, const StudioSubmitCommit*);
    // A nonblocking recovery check. True only when even work with a lost
    // receipt has completed or the device has been definitively abandoned.
    uint32_t (*quiescent)(void* context);
    void (*destroy)(void* context);
    // Optional per-slot timing in adapter ticks after the receipt retires.
    uint32_t (*timing)(void* context, uint32_t slot, uint64_t value, uint64_t* ticks, uint64_t* frequency);
    // Optional ABI 1 tail. The new context can adopt one view's history
    // from an identical installed module. Stage references only. The prior
    // context may still have work in flight and must survive rejected edits.
    int32_t (*inherit)(void* context, uint32_t view, const void* prior, uint32_t priorView);
} StudioSubmitPassApi;
// Manifest v1 exports studioSubmitPass. Manifest v2 exports
// studioSubmitPassByName and may also export studioRenderPassByName.
// Names are borrowed and case-sensitive. Return NULL for unsupported names
// or ABI versions. Returned tables remain immutable until the DLL unloads.
typedef const StudioSubmitPassApi* (*StudioSubmitPassEntry)(uint32_t abi);
typedef const StudioSubmitPassApi* (*StudioSubmitPassByNameEntry)(uint32_t abi, const char* name);
#ifdef __cplusplus
}
#endif
#endif
