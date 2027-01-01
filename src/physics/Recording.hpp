#pragma once
#include "Physics.hpp"

namespace studio {
// Create an independent CPU provider from a complete, contiguous logic
// recording. States contain tick zero and one state per accepted command.
// Command rows are copied while borrowed. The resulting provider retains
// no live solver, device or file and can serve independent readers.
PhysicsSdk recordedSolver(const PhysicsConfig&,std::span<const PhysicsInput> commands,
                          std::span<const PhysicsState> states);
}
