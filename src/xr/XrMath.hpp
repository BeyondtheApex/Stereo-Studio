#pragma once

#include <openxr/openxr.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <cmath>
#include <stdexcept>

namespace studio::xrmath {
inline glm::vec3 position(const XrPosef& p) {
    return {p.position.x,p.position.y,p.position.z};
}
inline glm::quat orientation(const XrPosef& p) {
    return {p.orientation.w,p.orientation.x,p.orientation.y,p.orientation.z};
}
inline bool finite(glm::vec3 v) {
    return std::isfinite(v.x)&&std::isfinite(v.y)&&std::isfinite(v.z);
}
inline bool validPose(const XrPosef& p) {
    const auto q=orientation(p);
    return finite(position(p)) && std::abs(glm::dot(q,q)-1.f)<.01f;
}

// OpenXR asymmetric tangents at z=-1. Vulkan positive-height viewport and [0,1] depth.
inline glm::mat4 projection(const XrFovf& fov,float nearZ,float farZ) {
    const float l=std::tan(fov.angleLeft),r=std::tan(fov.angleRight);
    const float u=std::tan(fov.angleUp),d=std::tan(fov.angleDown);
    if(!(nearZ>0 && farZ>nearZ && r>l && u>d && std::isfinite(farZ)
         && std::isfinite(l+r) && std::isfinite(u+d))) {
        throw std::runtime_error("OpenXR invalid near/far or asymmetric FOV");
    }
    glm::mat4 p(0.f);
    p[0][0]=2.f/(r-l); p[1][1]=2.f/(d-u);
    p[2][0]=(r+l)/(r-l); p[2][1]=(u+d)/(d-u);
    p[2][2]=-farZ/(farZ-nearZ); p[2][3]=-1.f;
    p[3][2]=-(nearZ*farZ)/(farZ-nearZ);
    return p;
}

struct Mapping {
    glm::vec3 anchor{0,1.52f,1.2f}, origin{0};
    glm::quat rotation{1,0,0,0};
    bool calibrated{};
    glm::vec3 point(const XrPosef& local) const {
        return anchor+rotation*(position(local)-origin);
    }
    glm::quat pose(const XrPosef& local) const {
        return glm::normalize(rotation*orientation(local));
    }
    glm::mat4 view(const XrPosef& local) const {
        return glm::mat4_cast(glm::conjugate(pose(local)))*
               glm::translate(glm::mat4(1.f),-point(local));
    }
};
} // namespace studio::xrmath
