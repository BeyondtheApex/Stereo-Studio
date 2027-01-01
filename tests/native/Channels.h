#pragma once
// Fixture-owned, independent C records. No dependency on player-specific
// messages or optional input adapters.
#include "native/Module.h"

typedef struct LevelChange {uint32_t level,remove;} LevelChange;
typedef struct Totals {uint32_t count,sum,updates,notifications;} Totals;
static const StudioChannel request={"meters.set","level.change",STUDIO_COMMAND,sizeof(LevelChange),4,8,STUDIO_ACCEPT};
static const StudioChannel level={"meters.level","uint32",STUDIO_COMPONENT,sizeof(uint32_t),4,16,STUDIO_EXPOSE};
static const StudioChannel changed={"meters.changed","uint32",STUDIO_EVENT,sizeof(uint32_t),4,8,STUDIO_EXPOSE};
// The mixed-input test builds the same CPU producer under a second port.
#ifndef STUDIO_TEST_TOTALS_NAME
#define STUDIO_TEST_TOTALS_NAME "meters.total"
#endif
static const StudioChannel totals={STUDIO_TEST_TOTALS_NAME,"totals.u32x4",STUDIO_RESOURCE,sizeof(Totals),4,1,STUDIO_EXPOSE};
