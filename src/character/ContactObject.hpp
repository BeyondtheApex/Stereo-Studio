#pragma once
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

namespace studio {
// World metres. A positive radius selects a sphere. Boxes have positive
// half extents and a unit quaternion rotating local axes into world space.
struct ContactObject {
    glm::vec3 position{},half{};
    glm::quat rotation{1,0,0,0};
    float radius{};
};
}
