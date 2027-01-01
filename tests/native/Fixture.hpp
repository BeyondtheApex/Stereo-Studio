#pragma once
#include <cstdint>
// Control plane for the failure-injection test only. The module receives
// this request through a separate export, unavailable to the player.
enum class Test:uint32_t {
    Use,Started,Ended,Entered,Observed,Errors,Pending,Release,Events,Applied,Periodic,
    Normal,BadAbi,BadSize,BadLayout,BadContract,Unknown,Duplicate,FailOpen,Stale,StaleSequence,
    Partial,BadQuaternion,InventGrip,Fault,Jam,EventOnly,DeliberatelySlow,NoContract,BadObjects,DuplicateObject
};
using Control=uint64_t (*)(Test,Test);
