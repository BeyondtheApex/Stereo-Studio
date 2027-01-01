#pragma once
#include <glm/vec3.hpp>

namespace studio::surface_detail {
// All positions are relative to the solid. The box is axis aligned here.
glm::dvec3 nearestToOrigin(glm::dvec3 a,glm::dvec3 b,glm::dvec3 c);
double signedBoxGap(glm::dvec3 a,glm::dvec3 b,glm::dvec3 c,glm::dvec3 halfExtents,
                    glm::dvec3& point,glm::dvec3& box);
}
