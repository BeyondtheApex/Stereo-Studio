#pragma once
#include <glm/glm.hpp>
namespace studio {
struct StereoView {
    glm::mat4 vp[2]{glm::mat4(1),glm::mat4(1)};
    glm::vec3 eye[2]{};
    float nearPlane=.025f, farPlane=45.f;
};
} // namespace studio
