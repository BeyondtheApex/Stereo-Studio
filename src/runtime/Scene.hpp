#pragma once
#include "core/Check.hpp"
#include "runtime/Views.hpp"
#include "contracts/generated/Camera.hpp"
#include "contracts/generated/Gpu.hpp"
#include "bridge/compute/Asset.hpp"
#include "capture/Capture.hpp"
#include "physics/SimulationStream.hpp"
#include <glm/glm.hpp>
#include <array>
#include <filesystem>
#include <optional>
#include <memory>
#include <string>
#include <vector>

namespace studio {
namespace fs=std::filesystem;
struct Camera : contract::CameraFields {
    static Camera from(const wire::Camera& external) noexcept {
        return Camera{contract::toCameraFields(external)};
    }
    glm::vec3 eye()const;
    StereoView views(float aspect)const;
};
struct Lighting : contract::LightingFields {
    float softness=1.5f;
};
struct Look : contract::LookFields {
    int style=0; // film, porcelain, ink, silver
};
struct World;
struct Scene : contract::SceneFields {
    std::shared_ptr<const World> world;
    Camera camera;
    Lighting light;
    Look look;
    decltype(contract::gpu::SceneData::userValues) userValues{};
    CaptureOutputs output;
    PhysicsConfig physics;
    glm::vec3 target{};
    bool grip=false,showProxy=false;
};
enum Effect : uint32_t { Glow=1,Grade=2,Film=3,Ink=4,Custom=5,Monochrome=6 };
struct FilterPlan;
struct RasterAlgorithm {
    bool shadows=true;
    std::array<uint32_t,8> order{Glow,Grade,Custom,Film};
    uint32_t count=4;
    std::shared_ptr<const FilterPlan> filters;
    bool equivalent(const RasterAlgorithm&)const;
};
// Immutable, resolved only when a pipeline overrides scene nodes. source
// keeps each compiled choice tied to the declarations which produced it.
struct PipelineAlgorithms {
    std::shared_ptr<const wire::OutputPlan> source;
    std::vector<std::optional<RasterAlgorithm>> local;
};
struct GraphPlan : RasterAlgorithm {
    bool temporal=true;
    uint32_t samples=1;
    float effectStrength=1.f;
    std::vector<std::string> nodes;
    std::shared_ptr<const PipelineAlgorithms> algorithms;
    const RasterAlgorithm* localAlgorithm(uint32_t i)const noexcept{
        if(!algorithms)return nullptr;
        auto& local=algorithms->local[i];
        return local?&*local:nullptr;
    }
    const RasterAlgorithm& algorithm(uint32_t i)const noexcept{
        if(auto* local=localAlgorithm(i))return *local;
        return *this;
    }
    void checkAlgorithms()const;
    std::shared_ptr<const wire::OutputPlan> outputs;
    std::shared_ptr<const gpu::compute::Asset> compute;
    std::shared_ptr<const gpu::compute::TemporalAsset> sampling;
    bool sameSampling(const GraphPlan& other)const{
        return sampling==other.sampling||(sampling&&other.sampling&&sampling->plan()==other.sampling->plan());
    }
    bool sameCompute(const GraphPlan& other)const{
        return compute==other.compute||(compute&&other.compute&&compute->plan()==other.compute->plan());
    }
    // Only used when installing a candidate, never on the frame path.
    bool sameOutputs(const GraphPlan& other)const{
        return outputs==other.outputs||(outputs&&other.outputs&&*outputs==*other.outputs);
    }
    std::string summary()const;
};
struct Viewport {
    int x{},y{},width{},height{},mode=0; // mono-left, right, stereo, anaglyph
};
struct PressurePacket;
struct DrawState {
    const Scene* scene{};
    StereoView views;
    const GraphPlan* graph{};
    PhysicsState physics;
    float time{},stepTime{};
    uint64_t version{};
    bool resetHistory{};
    float focusOverride{};
    const PressurePacket* pressure{};
    PhysicsRead simulation{},previous{};
    float simulationBlend{};
    std::optional<Camera> sceneCamera;
    bool controlPair{};
    float exposureOffset{};

    // Host control reference only. A user shader can remap the phase or
    // replace transforms without changing controls or causing a readback.
    std::optional<RigidPose> bodyPose(uint32_t id)const noexcept{
        if(!simulation)return {};
        if(!previous||!controlPair)return simulation->bodyPose(id);
        return PhysicsBracket{PhysicsMatch::Between,previous,simulation,simulationBlend}.bodyPose(id);
    }
};
} // namespace studio
