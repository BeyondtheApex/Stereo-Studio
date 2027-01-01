#pragma once
#include <stdint.h>

// Native modules can consume a solver publication without linking the solver,
// the ECS or a device API. All vectors are in world metres, impulses in N s.
#define STUDIO_CONTROL_FORMAT "target.v1"
#define STUDIO_MOTION_FORMAT "motion.v1"
typedef struct StudioControlTarget {
    uint64_t tick;
    float position[3];
    uint32_t grip;
} StudioControlTarget;
typedef struct StudioMotionSample {
    uint64_t tick,generation,topology;
    float hand[3],prop[3],impulse;
    uint32_t valid,entered,exited;
} StudioMotionSample;
