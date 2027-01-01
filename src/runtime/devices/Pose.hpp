#pragma once
#include "contracts/generated/Outputs.hpp"

namespace studio::devices {
inline bool unitRotation(const wire::RuntimePose& pose)noexcept{
    if(!pose.rotation)return true;
    double squared{};
    for(float v:*pose.rotation)squared+=double(v)*v;
    return squared>=.999&&squared<=1.001;
}
} // namespace studio::devices
