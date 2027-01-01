#pragma once
#include "runtime/Scene.hpp"
#include <array>
namespace studio {
using SurfaceVertex=contract::gpu::SurfaceVertex;
struct Mesh {
    std::vector<SurfaceVertex> vertices;
    std::vector<uint32_t> indices;
};
// Cold lookup for a named surface. For an ordinary stage draw these spans
// are never visited. Rows remap pre-posed vertex coordinates to unit axes.
struct StagePart {
    std::string name;
    uint32_t first,count;
    std::array<glm::vec4,3> axes{};
};
using StageIndex=std::vector<StagePart>;
// Optional diagnostic map from triangles to the same instance numbers
// as World::names. Reserved 0 is the prop and noBody is the hand proxy.
Mesh makeRoom(const Scene& scene,std::vector<uint32_t>* owners=nullptr,StageIndex* layout=nullptr);
} // namespace studio
