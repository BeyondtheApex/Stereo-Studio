#pragma once
// Trusted 64-bit C modules. All views expire at callback return. Tables
// and names are immutable until unload. Never throw across this boundary.
#include "Entity.h"
#include "Shared.h"
#if defined(_WIN32)
#define STUDIO_CALL __cdecl
#define STUDIO_EXPORT __declspec(dllexport)
#else
#define STUDIO_CALL
#define STUDIO_EXPORT __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif
#pragma pack(push,8)
#define STUDIO_ABI 2u

#define STUDIO_COMPONENT 1u
#define STUDIO_EVENT 2u
#define STUDIO_COMMAND 3u
#define STUDIO_RESOURCE 4u

// External visibility is opt-in. Only published CPU bytes are copied to
// observers. Resources default to local, including imported device memory.
#define STUDIO_EXPOSE 1u
#define STUDIO_ACCEPT 2u
#define STUDIO_READ 1u
#define STUDIO_WRITE 2u
#define STUDIO_WATCH 4u
#define STUDIO_CLEAR 1u
#define STUDIO_REMOVE 1u

#define STUDIO_BEFORE 1u
#define STUDIO_AFTER 2u
#define STUDIO_ASYNC 3u
#define STUDIO_LIVE_ONLY 1u
#define STUDIO_FEATURE_BATCH 1u
#define STUDIO_FEATURE_EVENTS 2u
#define STUDIO_FEATURE_ASYNC 4u
#define STUDIO_FEATURE_SHARED 8u
#define STUDIO_FEATURES (STUDIO_FEATURE_BATCH | STUDIO_FEATURE_EVENTS | STUDIO_FEATURE_ASYNC | STUDIO_FEATURE_SHARED)

// The channel is the complete schema of a binding. Names and format
// identifiers are resolved once. A shared declaration must agree exactly.
// 'capacity' is the maximum number of rows, not a size in bytes.
typedef struct StudioChannel {
    const char *name, *format;
    uint32_t kind, stride, alignment, capacity, flags;
    const StudioSharedSource* device; // optional resource backing, requires STUDIO_DATA_ID
} StudioChannel;

typedef struct StudioAccess {
    const StudioChannel* channel;
    uint32_t access;
} StudioAccess;

// Component rows require live targets. Events and commands may target
// a single entity or a whole world. A remove targets one component.
// The sender may propagate a correlation id through a response.
typedef struct StudioMark {
    StudioEntity target;
    uint64_t correlation;
    uint32_t operation, reserved;
} StudioMark;

typedef struct StudioRows {
    const void* data;
    const StudioMark* marks; // events, commands and component changes
    const StudioEntity* entities; // dense component result
    uint32_t count, stride;
    uint64_t sequence;
    int64_t timestampNs;
} StudioRows;

// An event with no readers and no telemetry has capacity zero. Skip
// construction in that case. Other outputs are never silently discarded.
typedef struct StudioWrite {
    void* data;
    StudioMark* marks; // null for a bulk resource
    uint32_t count, capacity;
    int64_t timestampNs;
    uint32_t flags;
    // Non-null only for a device resource. Set device->next and count
    // instead of writing payload bytes. A clear consumes no device slot.
    StudioSharedWrite* device;
} StudioWrite;

typedef struct StudioPort {
    StudioRows read, changes;
    StudioWrite write;
} StudioPort;

typedef struct StudioWorld {
    uint64_t world, entity, generation;
    double fixedHz;
    uint32_t replay;
} StudioWorld;

// Entity resolution is cold and limited to begin(). Keep only value handles.
typedef struct StudioStart {
    StudioWorld identity;
    const void* context;
    StudioEntity (STUDIO_CALL *find)(const void*,const char* scope,const char* name);
} StudioStart;

typedef struct StudioBatch {
    uint64_t frame, tick, skipped;
    double seconds, delay;
    uint32_t presented, retiring, periodic, count;
    StudioPort* ports; // declaration order. Only 'write' fields are writable.
    const void* cancellation;
    uint32_t (STUDIO_CALL *cancelled)(const void*);
} StudioBatch;

// BEFORE/AFTER callbacks execute on the ECS owner at a schedule boundary.
// ASYNC has immutable copies only. WATCH wakes on changes in addition to
// periodic admission. No watches and a zero rate selects every admission.
// Progress is per batch, never one ABI call per entity. Return 0 to disable
// this instance. A faulty batch cannot partially update the next reader.
typedef struct StudioSystem {
    const char* name;
    uint32_t phase, flags;
    double rateHz;
    uint32_t count;
    const StudioAccess* ports;
    void* (STUDIO_CALL *begin)(const StudioStart*);
    void (STUDIO_CALL *end)(void*);
    uint32_t (STUDIO_CALL *run)(void*,const StudioBatch*);
} StudioSystem;

// Optional cold entity declarations. Each (scope,name) is unique in the
// world. Resolve any module's entities in begin(), including forward references.
typedef struct StudioObject {
    const char *scope, *name;
} StudioObject;

typedef struct StudioLayout {
    uint32_t entity, channel, access, mark, port, start, batch, object, shared, slice, sharedWrite;
} StudioLayout;
#define STUDIO_LAYOUT {sizeof(StudioEntity),sizeof(StudioChannel),sizeof(StudioAccess),sizeof(StudioMark),sizeof(StudioPort),sizeof(StudioStart),sizeof(StudioBatch),sizeof(StudioObject),sizeof(StudioSharedSource),sizeof(StudioSharedSlice),sizeof(StudioSharedWrite)}

typedef struct StudioModule {
    uint32_t abi, bytes;
    uint64_t dataId; // STUDIO_DATA_ID for generated host types, zero for independent schemas
    uint32_t systemBytes, count;
    const StudioSystem* systems;
    StudioLayout layout;
    uint32_t objectCount;
    const StudioObject* objects;
} StudioModule;

// Export studio_module_v2. An unsupported request returns a null table.
typedef const StudioModule* (STUDIO_CALL *StudioQuery)(uint32_t abi,uint32_t features);
#pragma pack(pop)
#ifdef __cplusplus
}
#endif
