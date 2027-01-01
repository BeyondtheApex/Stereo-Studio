#pragma once
// Optional interaction channels. A module with its own types only needs Module.h.
#include "Module.h"
#include "contracts/generated/Native.h"
#pragma pack(push,8)
#define STUDIO_RIGHT 1u
#define STUDIO_LEFT 2u
#define STUDIO_DESKTOP 4u

typedef struct StudioFixedView {
    StudioRuntimePublication logical, raw;
    uint64_t tick;
    uint32_t has_solved;
    StudioRuntimeSolved solved;
    float grasp, separation;
    uint32_t contactId;
} StudioFixedView;

#define STUDIO_EDIT_NONE 0u
#define STUDIO_EDIT_ACCEPTED 1u
#define STUDIO_EDIT_STALE 2u
#define STUDIO_EDIT_CHANNEL 3u
#define STUDIO_EDIT_EXPIRED 4u
#define STUDIO_EDIT_POSE 5u
#define STUDIO_EDIT_RELEASED 6u
#define STUDIO_EDIT_FAILED 7u
#define STUDIO_EDIT_DISABLED 8u

// An acceptance is a committed input level, not a promise of a solver step.
// 'previous.solved' provides the actual consumption interval for that source.
typedef struct StudioControlResult {
    StudioRuntimePublication version;
    uint32_t status, mask;
} StudioControlResult;

typedef struct StudioControlView {
    StudioRuntimePublication version;
    uint64_t frame;
    StudioFixedView previous;
    StudioControlResult receipt;
    // The tick is the last completed step at admission. The first actual
    // consuming tick can only be read back in a later solved receipt.
    StudioRecordedPoll sample;
} StudioControlView;

// Return zero edits to pass through. Set 'source' to the control version,
// and include complete poses for each modified channel. Release, tracking,
// ownership, device id, original timestamps and lease are host-owned.
typedef struct StudioEdits {
    StudioRuntimePublication source;
    uint32_t mask;
    StudioRuntimePose right, left, desktop;
} StudioEdits;

typedef struct StudioEvent {
    uint64_t serial, tick, firstInputTick;
    double seconds;
    StudioEventType type;
    StudioOwner owner;
    uint32_t value, left, cancelled, applied;
    StudioBehaviorResult result;
} StudioEvent;

#pragma pack(pop)

#ifdef __cplusplus
#define STUDIO_VALUE inline constexpr
#else
#define STUDIO_VALUE static const
#endif
STUDIO_VALUE StudioChannel studio_control_sample={
    "control.sample","studio.control.v1",STUDIO_RESOURCE,sizeof(StudioControlView),8,1,0
};
STUDIO_VALUE StudioChannel studio_control_edits={
    "control.edit","studio.intent.v1",STUDIO_COMMAND,sizeof(StudioEdits),8,1,0
};
STUDIO_VALUE StudioChannel studio_fixed={
    "world.fixed","studio.fixed.v1",STUDIO_RESOURCE,sizeof(StudioFixedView),8,1,0
};
STUDIO_VALUE StudioChannel studio_actions={
    "world.actions","studio.action.v1",STUDIO_EVENT,sizeof(StudioEvent),8,512,0
};
#undef STUDIO_VALUE
