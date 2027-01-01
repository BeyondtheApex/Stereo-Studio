#pragma once
#include <optional>
#include "Scene.hpp"
#include <glm/gtc/quaternion.hpp>
#include <memory>
#include <span>
#include <algorithm>
namespace studio {
namespace wire {struct WorldInput;}
struct Instance {
    enum Kind{Box,Sphere,Tube,Mesh} kind=Box;
    enum Gate{Any,Pad,Wet,Dry} gate=Any;
    glm::vec3 center{},dimensions{},color{};
    glm::quat rotation{1,0,0,0};
    glm::vec2 radii{};
    uint32_t sides=32,object=0;
    float roughness=.5f,paint=0;
    bool caps=true,visible=true,relative=false;
    std::vector<glm::vec3> vertices;
    std::vector<uint32_t> indices;
};
using PointLamp=contract::gpu::PointLamp;
struct ForceWindow{float start{},end{};BodyLoad command;};
struct DriveKey {
    enum Ease {Smooth,Linear,Step} ease=Smooth;
    double t{};
    glm::vec3 position{},angle{};
    glm::quat rotation{1,0,0,0};
};
struct DriveInterval {
    double start{},end{};
    BodyDrive drive;
    bool velocity=true;
    std::vector<DriveKey> keys;
    BodyDrive sample(double t,float speed)const;
};
struct DriveLane {
    uint32_t id{};
    bool animation{};
    std::vector<DriveInterval> intervals;
    void append(double physical,double local,float speed,std::vector<BodyDrive>& dst)const;
};
struct World {
    PhysicsConfig physics;
    bool requireHost=false;
    struct Pressure {float preload{},strength{};};
    std::optional<Pressure> pressure;
    std::vector<Instance> instances;
    std::vector<ForceWindow> forces;
    std::vector<DriveLane> drives;
    std::vector<std::string> names;
    decltype(contract::gpu::SceneData::lamps) points{};
    glm::uvec4 lightParents{}; // two packed draw object IDs per component
    glm::vec3 center{0,1,0},color{.10f,.35f,.43f};
    uint32_t lights{};
    float shadowRadius=2.4f,propPaint=0;
    bool simulate() const{
        return physics.enableHand||physics.enableProp||physics.enablePad||physics.enableFluid||!forces.empty()||
               std::ranges::any_of(physics.bodies,[](const SceneBody& b){return b.mass>0;});
    }
    static std::shared_ptr<const World> compile(std::optional<wire::WorldInput>,double duration,double physicalEnd);
};
} // namespace studio
