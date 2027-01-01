#pragma once
#include "Recording.hpp"

namespace studio {

// Cold transport for CPU solver clips. Only fixed-width semantic fields are
// persisted, never device objects, native layouts, receipt pointers or modules.
inline constexpr size_t maxSolverRecordingBytes=64u*1024*1024;
std::vector<std::byte> encodeRecording(const PhysicsConfig&,std::span<const PhysicsInput>,
                                       std::span<const PhysicsState>);
struct RecordedScene {
    PhysicsConfig config;
    PhysicsSdk provider;
    uint32_t steps;
    RecordedScene(PhysicsConfig config,PhysicsSdk sdk,uint32_t steps)
        :config(std::move(config)),provider(std::move(sdk)),steps(steps){}
};
// Decode and admit the complete clip before exposing a scene. The digest
// protects against damaged transport only. The caller owns provenance.
RecordedScene decodeRecording(std::span<const std::byte>);

} // namespace studio
