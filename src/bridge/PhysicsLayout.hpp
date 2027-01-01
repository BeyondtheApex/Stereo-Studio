#pragma once
#include "runtime/resources/Simulation.hpp"
#include "../../shaders/poseLayout.slangh"
#include <stdexcept>

namespace studio::bridge {

inline uint32_t physicsElements(const PhysicsState& state,PhysicsSample::Buffer channel){
    if(channel==PhysicsSample::Pose)return state.gpu.bodyCount;
    const auto& shape=state.dynamics;
    const auto count=channel==PhysicsSample::Pad?
        uint64_t(shape.padColumns)*shape.padRows:uint64_t(shape.fluidCount);
    if(count>UINT32_MAX)throw std::overflow_error("Invalid dynamic element count");
    return uint32_t(count);
}

// The adapter owns the native layout. The consumer receives standard
// publication metadata and its shader interprets the record format.
struct PhysicsLayout {
    uint32_t firstByte{},strideBytes{},statusByte=UINT32_MAX;
};
inline constexpr PhysicsLayout physicsLayout(PhysicsSample::Buffer channel){
    if(channel==PhysicsSample::Pose)
        return {STUDIO_POSE_EXTRA,STUDIO_POSE_STRIDE,STUDIO_POSE_STATUS};
    if(channel==PhysicsSample::Pad||channel==PhysicsSample::Fluid)return {0,4u*sizeof(float)};
    throw std::invalid_argument("Unknown simulation channel");
}

} // namespace studio::bridge
