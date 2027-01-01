#pragma once
#include "../FixedWorld.hpp"

namespace studio::devices {
inline wire::RuntimePublication publication(resources::Version v) noexcept{
    return {int64_t(v.world),int64_t(v.generation),int64_t(v.sequence)};
}
inline wire::RuntimeSolved solved(const FixedInput& s) noexcept{
    return {s.input,int64_t(s.firstTick),int64_t(s.lastTick),s.pressed,s.cancelled};
}
} // namespace studio::devices
