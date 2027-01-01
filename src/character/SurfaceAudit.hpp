#pragma once
#include "Character.hpp"
#include <limits>
#include <glm/gtc/quaternion.hpp>

namespace studio {
class PressureProbe;
struct PressurePacket;

// Triangle IDs index the original bound section. Empty sections yield an
// infinite gap and no triangle IDs. Positions and gap are in world metres.
struct SurfaceContact {
    double gap=std::numeric_limits<double>::infinity();
    glm::dvec3 a{},b{};
    uint32_t triangleA=~0u,triangleB=~0u;
    uint64_t intersections{},crossings{};
};

// Optional CPU diagnostic. Bind once per topology, refit once per pose, then
// query the snapshot as often as needed. No renderer or physics dependency.
class SurfaceAudit {
public:
    SurfaceAudit();
    ~SurfaceAudit();
    SurfaceAudit(SurfaceAudit&&) noexcept;
    SurfaceAudit& operator=(SurfaceAudit&&) noexcept;
    SurfaceAudit(const SurfaceAudit&)=delete;
    SurfaceAudit& operator=(const SurfaceAudit&)=delete;

    void bind(const Character&,LimbSection,bool left);
    void refit(const Character&); // also accepts another instance of this asset

    // Use the same post-skin packet as the draw being inspected.
    void refit(const Character&,const PressureProbe&,const PressurePacket&);

    // The same tree works with arbitrary indexed world-space triangle meshes.
    // Refit reads only vertices referenced by the bound topology.
    void bind(std::span<const glm::uvec3> triangles,size_t vertexCount);
    void refit(std::span<const glm::vec3> worldPositions);
    size_t triangleCount() const noexcept;

    // Nonnegative distance between open surfaces. Intersections counts
    // touching or overlapping triangle pairs, including degenerate geometry.
    // Crossings counts transverse intersections through both face interiors.
    SurfaceContact query(const SurfaceAudit& other) const;

    // Gap is the signed minimum distance to a solid sphere. Intersections
    // includes tangencies, crossings counts triangles strictly inside or
    // penetrating the sphere. b is on the sphere. triangleB is unset.
    SurfaceContact sphere(glm::dvec3 center,double radius) const;

    // The same signed semantics for an oriented solid box. b lies on
    // its nearest face. Extents are half sizes measured along local axes.
    SurfaceContact box(glm::dvec3 center,glm::dvec3 halfExtents,
                       glm::dquat rotation={1,0,0,0}) const;

private:
    struct Data;
    std::unique_ptr<Data> data_;
};
}
