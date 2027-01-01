#pragma once
#include "Character.hpp"
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>

namespace studio {

// Optional post-skin correction. All spatial values use world metres. GPU
// consumers apply it only to the bound hand's vertices, after ordinary skin.
struct PressurePacket {
    glm::vec4 sphere{};   // centre xyz, radius
    glm::vec4 law{};      // preload, guard, contact slope, falloff extent
    glm::vec4 profile{};  // smooth maximum width, strength, reserved, reserved
    bool active()const noexcept{return sphere.w>0&&profile.y>0;}
};
static_assert(sizeof(PressurePacket)==48&&offsetof(PressurePacket,law)==16&&offsetof(PressurePacket,profile)==32);

struct PressureInput {
    glm::vec3 center{};
    float radius{};
    float amount{};                 // [0,1], supplied by the fixed-step contact
    float preload{.00138f};
    bool directed{};                // authored wrist, grip or controllers
    bool exact{};                   // run the full hand regardless of calibration
};

enum class PressurePath : uint8_t { Idle, Sparse, Full };
enum class PressureFallback : uint8_t {
    None, Requested, Directed, Uncalibrated, Radius, Scale, Load, Pose, Coverage, Unsafe
};
struct PressureResult {
    PressurePacket packet{};
    PressurePath path{};
    PressureFallback fallback{};
    uint32_t vertices{},triangles{},passes{};
    float initialGap=std::numeric_limits<float>::infinity();
    float finalGap=std::numeric_limits<float>::infinity();
};
struct PressureVertex {
    glm::vec3 position{},normal{},tangent{};
};
// Reference for audits and tools. Inactive packets are the identity.
PressureVertex applyPressure(PressureVertex vertex,const PressurePacket& packet);

// A probe owns its per-pose scratch storage. It can be bound to instances of
// the same immutable asset. Observe representative contacts during loading.
// seal() with no observations gives a full-resolution, untrained probe.
class PressureProbe {
public:
    PressureProbe();
    ~PressureProbe();
    PressureProbe(PressureProbe&&) noexcept;
    PressureProbe& operator=(PressureProbe&&) noexcept;
    PressureProbe(const PressureProbe&)=delete;
    PressureProbe& operator=(const PressureProbe&)=delete;
    void bind(const Character&,bool left,float radius);
    void observe(const Character&,glm::vec3 center);
    void seal();
    bool ready()const noexcept;
    // All affected source vertices, never the reduced CPU sample set.
    std::span<const uint32_t> vertices()const noexcept;
    // For optional surface diagnostics. Other body parts stay untouched.
    glm::vec3 point(const Character&,uint32_t index,const PressurePacket&)const;
    size_t sparseVertices()const noexcept;
    size_t sparseTriangles()const noexcept;
    PressureResult sample(const Character&,const PressureInput&);
private:
    struct Data;
    std::unique_ptr<Data> data_;
};
} // namespace studio
