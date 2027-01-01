#pragma once
#include "physics/Physics.hpp"
#include <algorithm>

inline glm::vec3 tableTarget(const studio::PhysicsConfig& config,uint64_t tick){
    const float alpha=std::min(1.f,float(tick)/50);
    const float depth=std::clamp((float(tick)-50)/32,0.f,1.f)-
                      std::clamp((float(tick)-160)/35,0.f,1.f);
    return config.handStart*(1-alpha)+glm::vec3{.16f,1.24f-depth*.33f,.38f}*alpha;
}
