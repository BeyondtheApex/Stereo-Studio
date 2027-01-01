#pragma once
#include <stdint.h>
// Optional device transport. Only providers need the generated fixed record
// definition from contracts/generated/Native.h. A source owns one or more
// independently returned allocations, each with its own pair of timelines.
#ifdef __cplusplus
extern "C" {
#endif
#pragma pack(push,8)
struct StudioSharedBufferInfo;
#define STUDIO_SHARED_FAILED 0u
#define STUDIO_SHARED_READY 1u
#define STUDIO_SHARED_PENDING 2u
typedef struct StudioSharedSource {
    uint32_t slots;
    // Nonblocking poll, at startup or on the reload reader. A module must
    // tolerate concurrent calls to its systems. Do not retain host pointers.
    // Return PENDING with no handles to retry, FAILED to reject the candidate.
    // On READY fill one generated description and
    // transfer three locally owned Win32 NT handles (allocation, available,
    // returned) to the host. No callback is kept on the recording path.
    // The host closes each non-null transferred handle even on failure.
    uint32_t (*open)(const char* source,uint32_t slot,struct StudioSharedBufferInfo* info,void* handles[3]);
} StudioSharedSource;
typedef struct StudioSharedSlice {
    uint64_t ready; // nonzero, increases independently on each allocation
    uint32_t slot,firstByte;
} StudioSharedSlice;
struct StudioSharedReceipt;
typedef struct StudioSharedWrite {
    StudioSharedSlice next;
    // Borrowed only for this invocation, indexed by allocation slot.
    // A submitted offer requires waiting for the matching returned point
    // on the producer device. A discarded one will never signal a return.
    // Neither outcome permits racing the producer's own pending work.
    const struct StudioSharedReceipt* receipts;
} StudioSharedWrite;
#pragma pack(pop)
#ifdef __cplusplus
}
#endif
